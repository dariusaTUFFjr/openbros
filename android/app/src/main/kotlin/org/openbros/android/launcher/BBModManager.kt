package org.openbros.android.launcher

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.File
import java.util.zip.ZipFile

/**
 * Official Battle Brothers GOG/PC DLC archive descriptor (`data_001.dat`..`data_010.dat`).
 */
data class BBDlcStatus(
    val archiveName: String,
    val displayName: String,
    val installed: Boolean,
    val sizeBytes: Long
)

/**
 * Battle Brothers community mod (`data/<mod>.zip`), toggled non-destructively via VFS hide-list.
 */
data class BBModEntry(
    val fileName: String,
    val displayName: String,
    val sizeBytes: Long,
    val enabled: Boolean,
    val isFramework: Boolean
)

/**
 * Named Battle Brothers Mod Profile (*Vanilla*, *Legends*, *Reforged*, *Custom*).
 */
data class BBModProfile(
    val name: String,
    val disabledMods: Set<String>
)

/**
 * Battle Brothers Mod & DLC Manager + dynamic banner art extractor.
 *
 * Unlike Warband (`Modules/<Name>/`), Battle Brothers mounts stacked `data/<mod>.zip` mods via PhysFS.
 * Disabling a mod NEVER deletes or moves the user's `.zip` — instead, the disabled archive name is
 * written to `hidden_mods.txt` and passed to `obs::platform::ModHideList` in `Win32Shim`/`CachingVfs`.
 */
object BBModManager {
    private val OFFICIAL_DLCS: List<Pair<String, String>> = listOf(
        "data_001.dat" to "Base Game",
        "data_002.dat" to "Supporter Edition",
        "data_003.dat" to "Lindwurm (Free DLC)",
        "data_004.dat" to "Beasts & Exploration",
        "data_005.dat" to "Kraken Banner",
        "data_006.dat" to "Warriors of the North",
        "data_007.dat" to "Nordic Banner",
        "data_008.dat" to "Blazing Deserts",
        "data_009.dat" to "Southern Banner",
        "data_010.dat" to "Of Flesh and Faith (Free DLC)"
    )

    val DEFAULT_PROFILES: List<String> = listOf("Vanilla", "Legends", "Reforged", "Custom")

    fun detectOfficialDlcs(installDir: File): List<BBDlcStatus> {
        val dataDir = File(installDir, "data")
        return OFFICIAL_DLCS.map { (archive, label) ->
            val file = File(dataDir, archive)
            BBDlcStatus(
                archiveName = archive,
                displayName = label,
                installed = file.isFile,
                sizeBytes = if (file.isFile) file.length() else 0L
            )
        }
    }

    fun hiddenModsFile(filesDir: File, profileName: String): File =
        File(UserStorage.modProfileDir(filesDir, profileName), "hidden_mods.txt")

    fun loadHiddenMods(filesDir: File, profileName: String): Set<String> {
        val f = hiddenModsFile(filesDir, profileName)
        if (!f.isFile) return emptySet()
        return runCatching {
            f.readLines(Charsets.UTF_8)
                .map { it.trim().lowercase() }
                .filter { it.isNotEmpty() && !it.startsWith("#") }
                .toSet()
        }.getOrDefault(emptySet())
    }

    fun saveHiddenMods(filesDir: File, profileName: String, hiddenMods: Set<String>) {
        val f = hiddenModsFile(filesDir, profileName)
        f.parentFile?.mkdirs()
        val body = hiddenMods.map { it.trim().lowercase() }
            .filter { it.isNotEmpty() }
            .sorted()
            .joinToString("\n")
        f.writeText(body, Charsets.UTF_8)
    }

    fun scanMods(installDir: File, filesDir: File, profileName: String): List<BBModEntry> {
        val dataDir = File(installDir, "data")
        if (!dataDir.isDirectory) return emptyList()
        val hidden = loadHiddenMods(filesDir, profileName)
        val isVanilla = profileName.equals("Vanilla", ignoreCase = true)
        return (dataDir.listFiles() ?: emptyArray())
            .filter { it.isFile && it.name.lowercase().endsWith(".zip") }
            .sortedBy { it.name.lowercase() }
            .map { file ->
                val lower = file.name.lowercase()
                val isFramework = lower.contains("mod_hooks") || lower.contains("msu") ||
                    lower.contains("modern_hooks") || lower.contains("stdlib")
                val enabled = if (isVanilla) false else !hidden.contains(lower)
                BBModEntry(
                    fileName = file.name,
                    displayName = prettifyModName(file.name),
                    sizeBytes = file.length(),
                    enabled = enabled,
                    isFramework = isFramework
                )
            }
    }

    /**
     * Computes the final non-destructive VFS hide-list passed to `:recomp` at launch.
     * In the `Vanilla` profile, all `data/<mod>.zip` mods are hidden while keeping official `.dat` packs.
     */
    fun computeEffectiveHideList(installDir: File, filesDir: File, profileName: String): List<String> {
        val mods = scanMods(installDir, filesDir, profileName)
        return mods.filter { !it.enabled }.map { "data/${it.fileName}" }
    }

    fun toggleMod(
        filesDir: File,
        profileName: String,
        fileName: String,
        enabled: Boolean
    ): Set<String> {
        val next = loadHiddenMods(filesDir, profileName).toMutableSet()
        val key = fileName.trim().lowercase()
        if (enabled) next.remove(key) else next.add(key)
        saveHiddenMods(filesDir, profileName, next)
        return next
    }

    /**
     * Extracts dynamic hero artwork (`ModuleArt` equivalent) from the highest-priority enabled
     * mod `.zip` or `data_001.dat` (`gfx/ui/screens/title_screen.jpg` / `loading_screen_01.jpg`).
     */
    fun extractBannerArt(installDir: File, enabledMods: List<BBModEntry>): Bitmap? {
        val dataDir = File(installDir, "data")
        val candidates = enabledMods.filter { it.enabled }.map { File(dataDir, it.fileName) }.reversed() +
            listOf(File(dataDir, "data_010.dat"), File(dataDir, "data_008.dat"), File(dataDir, "data_001.dat"))
        val artPaths = listOf(
            "gfx/ui/screens/title_screen.jpg",
            "gfx/ui/screens/title_screen.png",
            "gfx/ui/screens/loading_screen_01.jpg",
            "gfx/ui/screens/loading_screen_02.jpg"
        )
        for (archive in candidates) {
            if (!archive.isFile) continue
            runCatching {
                ZipFile(archive).use { zip ->
                    for (entryPath in artPaths) {
                        val entry = zip.getEntry(entryPath) ?: continue
                        zip.getInputStream(entry).use { stream ->
                            val bmp = BitmapFactory.decodeStream(stream)
                            if (bmp != null) return bmp
                        }
                    }
                }
            }
        }
        return null
    }

    private fun prettifyModName(fileName: String): String =
        fileName.removeSuffix(".zip")
            .removePrefix("mod_")
            .replace('_', ' ')
            .replace('-', ' ')
            .split(' ')
            .filter { it.isNotBlank() }
            .joinToString(" ") { word ->
                word.replaceFirstChar { if (it.isLowerCase()) it.titlecase() else it.toString() }
            }
}
