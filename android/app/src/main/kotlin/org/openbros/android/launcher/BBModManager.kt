package org.openbros.android.launcher

import java.io.File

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
    val isFramework: Boolean,
    /** The mods in it, and what they ask for: see [ModFacts]. */
    val ids: Set<String> = emptySet(),
    val needs: List<ModRule> = emptyList()
)

/**
 * Battle Brothers Mod & DLC Manager.
 *
 * Unlike Warband (`Modules/<Name>/`), Battle Brothers mounts stacked `data/<mod>.zip` mods via PhysFS.
 * Disabling a mod NEVER deletes or moves the user's `.zip` — instead, the disabled archive name is
 * written to `hidden_mods.txt` and passed to `obs::platform::ModHideList` in `Win32Shim`.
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

    /** The player's own profile. What the others have on is fixed. */
    const val CUSTOM = "Custom"
    val DEFAULT_PROFILES: List<String> = listOf("Vanilla", ModPacks.LEGENDS.name, ModPacks.REFORGED.name, CUSTOM)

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
        val zips = (dataDir.listFiles() ?: emptyArray())
            .filter { it.isFile && it.name.lowercase().endsWith(".zip") && !EditorFiles.isOurs(it.name) }
            .sortedBy { it.name.lowercase() }
            .let { ModIndex.of(it, File(UserStorage.userDir(filesDir), "mods_index.json")) }
        val chosen = ModPacks.chosenFor(profileName, zips)
        return zips.map { (file, facts) ->
            val lower = file.name.lowercase()
            val isFramework = lower.contains("mod_hooks") || lower.contains("msu") ||
                lower.contains("modern_hooks") || lower.contains("stdlib")
            val enabled = when {
                isVanilla -> false
                chosen != null -> file.name in chosen
                else -> !hidden.contains(lower)
            }
            BBModEntry(
                fileName = file.name,
                displayName = ModPacks.nameOf(facts.ids) ?: prettifyModName(file.name),
                sizeBytes = file.length(),
                enabled = enabled,
                isFramework = isFramework,
                ids = facts.ids,
                needs = facts.needs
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

    /** What is off after the player switched one of [mods], the list of the profile that is shown. */
    fun hiddenAfterToggle(mods: List<BBModEntry>, fileName: String, enabled: Boolean): Set<String> =
        mods.filter { if (it.fileName == fileName) !enabled else !it.enabled }.mapTo(HashSet()) { it.fileName.lowercase() }

    /**
     * The first time, the player's own profile is a copy of the one they come from: with every mod on it would mix Legends
     * and Reforged.
     */
    fun startCustom(filesDir: File, mods: List<BBModEntry>) {
        if (mods.isEmpty() || hiddenModsFile(filesDir, CUSTOM).isFile) return
        saveHiddenMods(filesDir, CUSTOM, mods.filter { !it.enabled }.mapTo(HashSet()) { it.fileName.lowercase() })
    }

    /**
     * Whether a choice of the player's own would be lost if their profile had the mods of [hidden] off instead. [mods] is
     * the profile that is shown: a plain copy of it is no loss.
     */
    fun wouldReplaceCustom(filesDir: File, mods: List<BBModEntry>, hidden: Set<String>): Boolean {
        if (!hiddenModsFile(filesDir, CUSTOM).isFile) return false
        val now = loadHiddenMods(filesDir, CUSTOM)
        return mods.any { (it.fileName.lowercase() in now) != (it.fileName.lowercase() in hidden) } &&
            mods.any { (it.fileName.lowercase() in now) == it.enabled }
    }

    /**
     * Legends and Reforged could be changed by the player once. A set that has other mods on than theirs moves to the
     * player's own profile, unless that is in use. Returns the profile to go on with.
     */
    fun moveOldChanges(installDir: File, filesDir: File, profileName: String): String {
        var profile = profileName
        val done = File(UserStorage.modProfileDir(filesDir, CUSTOM).parentFile, "presets_are_fixed")
        val mods = scanMods(installDir, filesDir, CUSTOM)
        val presets = DEFAULT_PROFILES.filter { ModPacks.of(it) != null }.sortedByDescending { it == profileName }
        for (preset in presets) {
            val old = hiddenModsFile(filesDir, preset)
            // Without a file the profile that was in use had every mod on. With both big mods that never ran.
            val used = old.isFile || preset == profileName && !done.exists() && ModPacks.active(mods).size < 2
            if (!used || mods.isEmpty()) continue
            val hidden = loadHiddenMods(filesDir, preset)
            val same = scanMods(installDir, filesDir, preset).all { it.enabled == (it.fileName.lowercase() !in hidden) }
            if (!same) {
                if (hiddenModsFile(filesDir, CUSTOM).isFile) continue
                saveHiddenMods(filesDir, CUSTOM, hidden)
                if (preset == profileName) profile = CUSTOM
            }
            old.delete()
        }
        runCatching { done.parentFile?.mkdirs(); done.createNewFile() }
        // Without a file of its own Custom has every mod on. From here on that is the player's choice.
        if (profile == CUSTOM && mods.isNotEmpty() && !hiddenModsFile(filesDir, CUSTOM).isFile) saveHiddenMods(filesDir, CUSTOM, emptySet())
        return profile
    }

    /** What the player has off stays off after an update, which can come with another file name. */
    fun keepOff(filesDir: File, before: Set<String>, now: Set<String>) {
        if (!hiddenModsFile(filesDir, CUSTOM).isFile) return
        val hidden = loadHiddenMods(filesDir, CUSTOM)
        val (off, on) = before.partition { it.lowercase() in hidden }
        // With two versions there, the player had only the other one off.
        val gone = off.filter { it !in now }.map(::prettifyModName).toSet() - on.map(::prettifyModName).toSet()
        val updated = now.filter { it !in before && prettifyModName(it) in gone }
        if (updated.isNotEmpty()) saveHiddenMods(filesDir, CUSTOM, hidden + updated)
    }

    private val VERSION_AT_END = Regex("""[-_ ]+v?\d+(?:[._-]\d+)*(?:[-_.]?(?:alpha|beta|rc)[-_.]?\d*)?$""", RegexOption.IGNORE_CASE)

    private val ZIP_END = Regex("""(?: ?\(\d+\))?\.zip$""", RegexOption.IGNORE_CASE) // `mod (1).zip`: downloaded twice

    internal fun prettifyModName(fileName: String): String =
        fileName.replace(ZIP_END, "")
            .replace(VERSION_AT_END, "")
            .removePrefix("mod_")
            .replace('_', ' ')
            .replace('-', ' ')
            .split(' ')
            .filter { it.isNotBlank() }
            .joinToString(" ") { word ->
                word.replaceFirstChar { if (it.isLowerCase()) it.titlecase() else it.toString() }
            }
}
