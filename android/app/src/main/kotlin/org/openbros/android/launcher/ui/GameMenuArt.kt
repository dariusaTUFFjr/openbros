package org.openbros.android.launcher.ui

import android.graphics.Bitmap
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
data class ButtonArt(
    val normal: ImageBitmap?,
    val lit: ImageBitmap?,
    /** How far below the middle of the picture the button in it lies, as a part of the height. */
    val centerShift: Float = 0f
)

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

        private const val LONGEST_SIDE = 2560

        /** A mod may bring a picture that would not fit into the app's memory at its full size. */
        private fun decodeForScreen(bytes: ByteArray): Bitmap? {
            val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
            var smaller = 1
            while (maxOf(options.outWidth, options.outHeight) / smaller > LONGEST_SIDE) smaller *= 2
            options.inJustDecodeBounds = false
            options.inSampleSize = smaller
            return BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
        }

        /** [inGame] leaves out what only the launcher shows. Slow (opens archives, decodes pictures): call it off the main thread. Never throws. */
        fun load(installDir: File, mods: List<BBModEntry>, fontCacheDir: File, seed: Int, inGame: Boolean = false): GameMenuArt {
            val dataDir = File(installDir, "data")
            // Like the game: a mod's file replaces the original.
            val archives = (mods.filter { it.enabled }.map { it.fileName }.reversed() + "data_001.dat")
                .map { File(dataDir, it) }
                .filter { it.isFile }
                .mapNotNull { file -> runCatching { file to ZipFile(file) }.getOrNull() }
            try {
                fun <T> read(path: String, decode: (File, InputStream) -> T?): T? = archives.firstNotNullOfOrNull { (file, zip) ->
                    runCatching {
                        zip.getEntry(path)?.takeIf { it.size < 64_000_000 }?.let { entry -> zip.getInputStream(entry).use { decode(file, it) } }
                    }.getOrNull()
                }

                fun picture(path: String): ImageBitmap? =
                    read(path) { _, input -> decodeForScreen(input.readBytes()) }?.asImageBitmap()

                fun font(path: String): FontFamily? {
                    val name = path.substringAfterLast('/')
                    return read(path) { archive, input ->
                        // Another mod, or a new version of it, may bring another font of the same name.
                        val from = "${archive.name}:${archive.length()}:${archive.lastModified()}".hashCode()
                        val file = File(fontCacheDir, "${Integer.toHexString(from)}_$name")
                        if (!file.isFile || file.length() == 0L) {
                            fontCacheDir.mkdirs()
                            val part = File(fontCacheDir, "$name.part")
                            part.outputStream().use { input.copyTo(it) }
                            if (!part.renameTo(file)) return@read null
                        }
                        FontFamily(Typeface.createFromFile(file))
                    }
                }

                return GameMenuArt(
                    background = picture(BACKGROUNDS[Math.floorMod(seed, BACKGROUNDS.size)]),
                    banner = if (inGame) null else picture("$SKIN/main_menu_banner.png"),
                    dialog = picture("$SKIN/dialog_background_01.png"),
                    menuButton = if (inGame) ButtonArt(null, null) else ButtonArt(
                        picture("$SKIN/button_04_default.png"), picture("$SKIN/button_04_hovered.png"), 2f / 43f
                    ),
                    smallButton = ButtonArt(
                        picture("$SKIN/button_01_default.png"), picture("$SKIN/button_01_hovered.png"), -2f / 43f
                    ),
                    titleFont = font("gfx/fonts/cinzel/Cinzel-Bold.ttf") ?: FontFamily.Serif,
                    textFont = font("gfx/fonts/free_universal/FreeUniversal-Regular-edited.ttf") ?: FontFamily.Default
                )
            } finally {
                archives.forEach { (_, zip) -> runCatching { zip.close() } }
            }
        }
    }
}

val LocalGameMenuArt = staticCompositionLocalOf { GameMenuArt() }
