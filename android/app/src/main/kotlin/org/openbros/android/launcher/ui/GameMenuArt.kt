package org.openbros.android.launcher.ui

import android.graphics.BitmapFactory
import android.graphics.Typeface
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.text.font.FontFamily
import org.openbros.android.launcher.BBModEntry
import java.io.File
import java.io.InputStream
import java.util.zip.ZipFile

/** Default and lit-up picture of one of the game's button styles. */
data class ButtonArt(val normal: ImageBitmap?, val lit: ImageBitmap?)

/**
 * The game's own main menu pictures and fonts, read from the copy the player imported. OpenBros ships
 * none of them, so there is no menu until a game was imported.
 */
data class GameMenuArt(
    val background: ImageBitmap? = null,
    val banner: ImageBitmap? = null,
    val dialog: ImageBitmap? = null,
    val menuButton: ButtonArt = ButtonArt(null, null),
    val smallButton: ButtonArt = ButtonArt(null, null),
    /** Expansion archive name (`data_004.dat`) to its menu icon. */
    val dlcIcons: Map<String, ImageBitmap> = emptyMap(),
    val titleFont: FontFamily = FontFamily.Serif,
    val textFont: FontFamily = FontFamily.Default
) {
    /** Whether the menu can be drawn. False means that the imported archive is damaged. */
    val complete: Boolean
        get() = background != null && banner != null && dialog != null &&
            menuButton.normal != null && smallButton.normal != null

    companion object {
        private const val SKIN = "gfx/ui/skin"

        // The four pictures the game picks from for its main menu.
        private val BACKGROUNDS = listOf("08", "09", "10", "11").map { "gfx/ui/screens/loading_screen_$it.jpg" }

        private val DLC_ICONS = mapOf(
            "data_003.dat" to "gfx/ui/images/dlc_1.png",
            "data_004.dat" to "gfx/ui/images/dlc_2.png",
            "data_006.dat" to "gfx/ui/images/dlc_4.png",
            "data_008.dat" to "gfx/ui/images/dlc_6.png",
            "data_010.dat" to "gfx/ui/images/dlc_8.png"
        )

        /** Slow (opens archives, decodes pictures): call it off the main thread. Never throws. */
        fun load(installDir: File, mods: List<BBModEntry>, fontCacheDir: File, seed: Int): GameMenuArt {
            val dataDir = File(installDir, "data")
            // Like the game: a mod's file replaces the original.
            val archives = (mods.filter { it.enabled }.map { it.fileName }.reversed() + "data_001.dat")
                .map { File(dataDir, it) }
                .filter { it.isFile }
                .mapNotNull { runCatching { ZipFile(it) }.getOrNull() }
            try {
                fun <T> read(path: String, decode: (InputStream) -> T?): T? = archives.firstNotNullOfOrNull { zip ->
                    runCatching {
                        zip.getEntry(path)?.let { entry -> zip.getInputStream(entry).use { decode(it) } }
                    }.getOrNull()
                }

                fun picture(path: String): ImageBitmap? =
                    read(path) { BitmapFactory.decodeStream(it) }?.asImageBitmap()

                fun font(path: String): FontFamily? {
                    val file = File(fontCacheDir, path.substringAfterLast('/'))
                    return runCatching {
                        if (!file.isFile || file.length() == 0L) {
                            fontCacheDir.mkdirs()
                            val part = File(fontCacheDir, file.name + ".part")
                            read(path) { input -> part.outputStream().use { input.copyTo(it) } } ?: return null
                            if (!part.renameTo(file)) return null
                        }
                        FontFamily(Typeface.createFromFile(file))
                    }.getOrNull()
                }

                return GameMenuArt(
                    background = picture(BACKGROUNDS[Math.floorMod(seed, BACKGROUNDS.size)]),
                    banner = picture("$SKIN/main_menu_banner.png"),
                    dialog = picture("$SKIN/dialog_background_01.png"),
                    menuButton = ButtonArt(
                        picture("$SKIN/button_04_default.png"), picture("$SKIN/button_04_hovered.png")
                    ),
                    smallButton = ButtonArt(
                        picture("$SKIN/button_01_default.png"), picture("$SKIN/button_01_hovered.png")
                    ),
                    dlcIcons = DLC_ICONS.mapNotNull { (archive, path) -> picture(path)?.let { archive to it } }.toMap(),
                    titleFont = font("gfx/fonts/cinzel/Cinzel-Bold.ttf") ?: FontFamily.Serif,
                    textFont = font("gfx/fonts/free_universal/FreeUniversal-Regular-edited.ttf") ?: FontFamily.Default
                )
            } finally {
                archives.forEach { runCatching { it.close() } }
            }
        }
    }
}

val LocalGameMenuArt = staticCompositionLocalOf { GameMenuArt() }
