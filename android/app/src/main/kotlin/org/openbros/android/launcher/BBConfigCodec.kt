package org.openbros.android.launcher

import android.content.Context
import java.io.File

/**
 * Battle Brothers & OpenBros launcher configuration codec (`config.cfg` + Android prefs).
 *
 * Supports lossless round-tripping of user-edited settings, Simple/Advanced presets,
 * automatic device aspect-ratio widescreen scaling, Coherent WebView UI scale,
 * combat haptics, and crash-safe Ironman auto-backup.
 */
data class OpenBrosConfig(
    val activeProfile: String = "Vanilla",
    val aspectMode: String = "auto_widescreen", // "auto_widescreen", "fit_16_9"
    val uiScalePercent: Int = 100,              // 60..100: 100 is the largest that fits the screen
    val scaledUi: Boolean = true,               // the game's menus sized for the screen, not as on a PC
    val battleButtonPercent: Int = 100,         // 100..200: larger buttons in battles
    val fpsCap: Int = 60,                       // `ScreenRates.choices`, 0 (uncapped)
    val combatHaptics: Boolean = true,
    val ironmanCrashBackup: Boolean = true,
    val fitWindows: Boolean = true,             // the page's window and text fitters
    val fastCode: Boolean = true,               // native code in place of the game's, and the picture store
    val editorInGame: Boolean = false,          // OpenBreditor also without a save that is opened in it
    val updateCheck: Boolean = true,            // asks GitHub for a newer OpenBros, twice a day at most
    val hardwareCursor: Boolean = true,
    val installTreeUri: String = "",
    val saveMirrorTreeUri: String = "",
    val extraLaunchArgs: String = ""
)

object BBConfigCodec {
    private const val PREFS_NAME = "openbros_launcher_config"

    fun load(context: Context): OpenBrosConfig {
        val p = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        return OpenBrosConfig(
            activeProfile = p.getString("active_profile", "Vanilla").orEmpty().ifBlank { "Vanilla" },
            aspectMode = p.getString("aspect_mode", "auto_widescreen").orEmpty(),
            uiScalePercent = p.getInt("ui_scale_percent", 100).coerceIn(60, 100),
            scaledUi = p.getBoolean("scaled_ui", true),
            battleButtonPercent = p.getInt("battle_button_percent", 100).coerceIn(100, 200),
            fpsCap = p.getInt("fps_cap", 60),
            combatHaptics = p.getBoolean("combat_haptics", true),
            ironmanCrashBackup = p.getBoolean("ironman_crash_backup", true),
            fitWindows = p.getBoolean("fit_windows", true),
            fastCode = p.getBoolean("fast_code", true),
            editorInGame = p.getBoolean("editor_in_game", false),
            updateCheck = p.getBoolean("update_check", true),
            hardwareCursor = p.getBoolean("hardware_cursor", true),
            installTreeUri = p.getString("install_tree_uri", "").orEmpty(),
            saveMirrorTreeUri = p.getString("save_mirror_tree_uri", "").orEmpty(),
            extraLaunchArgs = p.getString("extra_launch_args", "").orEmpty()
        )
    }

    fun save(context: Context, cfg: OpenBrosConfig) {
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
            .putString("active_profile", cfg.activeProfile)
            .putString("aspect_mode", cfg.aspectMode)
            .putInt("ui_scale_percent", cfg.uiScalePercent.coerceIn(60, 100))
            .putBoolean("scaled_ui", cfg.scaledUi)
            .putInt("battle_button_percent", cfg.battleButtonPercent.coerceIn(100, 200))
            .putInt("fps_cap", cfg.fpsCap)
            .putBoolean("combat_haptics", cfg.combatHaptics)
            .putBoolean("ironman_crash_backup", cfg.ironmanCrashBackup)
            .putBoolean("fit_windows", cfg.fitWindows)
            .putBoolean("fast_code", cfg.fastCode)
            .putBoolean("editor_in_game", cfg.editorInGame)
            .putBoolean("update_check", cfg.updateCheck)
            .putBoolean("hardware_cursor", cfg.hardwareCursor)
            .putString("install_tree_uri", cfg.installTreeUri)
            .putString("save_mirror_tree_uri", cfg.saveMirrorTreeUri)
            .putString("extra_launch_args", cfg.extraLaunchArgs)
            .apply()
    }

    /**
     * Lossless key=value serializer for `Documents/Battle Brothers/config.cfg` overrides,
     * preserving unknown keys written by the game or community mods.
     */
    fun mergeConfigCfg(file: File, updates: Map<String, String>) {
        val lines = if (file.isFile) file.readLines(Charsets.UTF_8).toMutableList() else mutableListOf()
        val remaining = updates.toMutableMap()
        for (i in lines.indices) {
            val line = lines[i]
            val eq = line.indexOf('=')
            if (eq <= 0) continue
            val key = line.substring(0, eq).trim()
            val replacement = remaining.remove(key) ?: continue
            lines[i] = "$key = $replacement"
        }
        for ((k, v) in remaining) {
            lines.add("$k = $v")
        }
        file.parentFile?.mkdirs()
        file.writeText(lines.joinToString("\n") + "\n", Charsets.UTF_8)
    }
}
