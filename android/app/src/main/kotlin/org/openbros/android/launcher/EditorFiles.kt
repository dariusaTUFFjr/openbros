package org.openbros.android.launcher

import android.content.Context
import android.util.Log
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

/**
 * OpenBreditor, the editor of brothers. One half is a script that the game runs as if it came from a mod, in every
 * profile. The other half belongs to the game's page.
 */
object EditorFiles {
    /** Ours, not one of the player's mods: no list shows it, and no profile hides it. */
    const val ZIP = "openbreditor.zip"

    /** Copied with the game folder it may be written in another way. */
    fun isOurs(fileName: String): Boolean = fileName.equals(ZIP, ignoreCase = true)

    class Editor(val script: ByteArray, val page: String)

    /** Without its files there is only no editor. */
    fun load(context: Context): Editor = try {
        fun read(name: String) = context.assets.open("openbreditor/$name").use { it.readBytes() }
        val css = read("openbreditor.css").toString(Charsets.UTF_8)
        val js = read("openbreditor.js").toString(Charsets.UTF_8)
        Editor(read("openbreditor.nut"), "<style>$css</style><script>$js</script>")
    } catch (e: Exception) {
        Log.e("OpenBros", "No editor", e)
        Editor(ByteArray(0), "")
    }

    /** Puts [script] where the game looks for scripts. An empty one takes the editor away. */
    fun install(installDir: File, script: ByteArray) {
        val dataDir = File(installDir, "data")
        val target = File(dataDir, ZIP)
        if (!dataDir.isDirectory) return
        try {
            if (script.isEmpty()) {
                target.delete()
                return
            }
            val zip = zipOf(script)
            if (target.isFile && target.length() == zip.size.toLong() && target.readBytes().contentEquals(zip)) return
            val part = File(dataDir, "$ZIP.part")
            part.writeBytes(zip)
            if (!part.renameTo(target)) part.delete()
        } catch (e: Exception) { // a full storage, for example
            Log.e("OpenBros", "The editor could not be installed", e)
        }
    }

    /** The same bytes each time, so that a file that is there already can be recognised. */
    internal fun zipOf(script: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        ZipOutputStream(out).use { zip ->
            zip.putNextEntry(ZipEntry("scripts/config/openbreditor.nut").apply { time = 946_684_800_000 }) // the year 2000
            zip.write(script)
            zip.closeEntry()
        }
        return out.toByteArray()
    }
}
