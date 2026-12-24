package org.openbros.android.launcher

import java.io.File

/**
 * Permanent app-private user storage layout for OpenBros (ported from OpenWSE2 `UserStorage.kt`).
 *
 * Keeps Battle Brothers saves, `config.cfg`, per-mod profiles, PGO profiles, and crash reports
 * under `filesDir/bb/user/`, strictly separated from disposable SAF read-through and LLVM `.so`
 * caches under `filesDir/recomp/cache/`.
 */
object UserStorage {
    fun userDir(filesDir: File): File = File(filesDir, "bb/user")

    fun documentsDir(filesDir: File): File = File(userDir(filesDir), "Documents/Battle Brothers")

    fun savegamesDir(filesDir: File): File = File(documentsDir(filesDir), "savegames")

    fun configFile(filesDir: File): File = File(documentsDir(filesDir), "config.cfg")

    fun profilesRoot(filesDir: File): File = File(userDir(filesDir), "profiles")

    fun pgoProfileFile(filesDir: File): File = File(userDir(filesDir), "obs_pgo.txt")

    fun crashReportFile(filesDir: File): File = File(userDir(filesDir), "bb_report.txt")

    fun gameLogHtmlFile(filesDir: File): File = File(documentsDir(filesDir), "log.html")

    fun safCacheDir(filesDir: File): File = File(filesDir, "recomp/cache/saf_vfs")

    fun recompSoCacheDir(filesDir: File): File = File(filesDir, "recomp/cache/arm64_so")

    /** Set by the game when the translated code was made with an older version of the translator. */
    fun oldTranslationMark(filesDir: File): File = File(userDir(filesDir), "old_translation")

    /** Size and date of the prepared zip that was imported last from the game folder. */
    fun importedZipMark(filesDir: File): File = File(userDir(filesDir), "imported_zip")

    fun modProfileDir(filesDir: File, profileName: String): File {
        val safe = profileName.trim().ifEmpty { "Vanilla" }
            .replace(Regex("""[^A-Za-z0-9._-]"""), "_")
        return File(profilesRoot(filesDir), safe)
    }

    fun dirSizeBytes(dir: File): Long {
        if (!dir.exists()) return 0L
        return dir.walkTopDown().filter { it.isFile }.sumOf { it.length() }
    }

    fun clearDirContents(dir: File): Boolean {
        if (!dir.exists()) return true
        var ok = true
        dir.listFiles()?.forEach { child ->
            if (!child.deleteRecursively()) ok = false
        }
        return ok
    }
}
