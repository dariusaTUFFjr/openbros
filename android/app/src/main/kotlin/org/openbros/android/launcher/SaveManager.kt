package org.openbros.android.launcher

import android.content.Context
import android.net.Uri
import androidx.documentfile.provider.DocumentFile
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.nio.BufferUnderflowException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

data class BBSaveHeaderInfo(
    val valid: Boolean,
    val companyName: String = "",
    val day: Int = 1,
    val ironman: Boolean = false,
    /** 0 to 3, or -1 when the save does not say it. */
    val difficulty: Int = -1,
    /** The ids of the mods it was made with. */
    val mods: Set<String> = emptySet(),
    val error: String = "",
    /** Not a campaign: mods keep their settings in files like saves. */
    val settings: Boolean = false
) {
    /** The profile that has these mods on. */
    val profile: String get() = ModPacks.profileOf(mods)
}

data class SaveBackupEntry(
    val file: File,
    val backupIndex: Int,
    val sizeBytes: Long,
    val lastModifiedMs: Long
)

data class SaveSlotEntry(
    val file: File,
    val fileName: String,
    val sizeBytes: Long,
    val lastModifiedMs: Long,
    val header: BBSaveHeaderInfo,
    val backups: List<SaveBackupEntry>,
    val deleted: Boolean = false
)

/**
 * Battle Brothers Save Manager & Ironman-Safe Atomic Backup System
 * (ported from OpenWSE2 `SaveManager.kt` and adapted for Battle Brothers `.sav` files).
 */
object SaveManager {
    private const val HEADER_BYTES = 1 shl 18 // with room for a long list of mods
    private const val FIRST_READ = 1 shl 13
    private const val MIRROR_PREFS = "openbros_save_mirror_sync"
    private const val MIRROR_TIME = "last copied" // no save has such a name
    private const val MIRROR_FOLDER = "OpenBros_Saves"
    private const val KEPT_BACKUPS = 3
    private const val MAX_SAVE_BYTES = 64 shl 20
    private const val SPARE_BYTES = 256L shl 20 // the game needs room for its own saves
    private val BACKUP_NAME = Regex("""(.+\.sav)\.bak[1-3]""", RegexOption.IGNORE_CASE)

    fun resetMirrorSyncState(context: Context) {
        context.getSharedPreferences(MIRROR_PREFS, Context.MODE_PRIVATE).edit().clear().apply()
    }

    fun primarySaveDir(filesDir: File): File = UserStorage.savegamesDir(filesDir)

    fun inspectSaveFile(file: File): BBSaveHeaderInfo {
        if (!file.isFile || file.length() < 16L) {
            return BBSaveHeaderInfo(valid = false, error = "Save file is missing or too small.")
        }
        return runCatching {
            // Nearly always the first few KB have all of it. This runs for each save whenever the launcher shows.
            fun read(bytes: Int) = parseHeaderBytes(file.inputStream().use { it.readUpTo(bytes) })
            read(FIRST_READ).takeIf { it.valid || file.length() <= FIRST_READ } ?: read(HEADER_BYTES)
        }.getOrElse { t ->
            BBSaveHeaderInfo(valid = false, error = t.message ?: "Unable to read save.")
        }
    }

    /**
     * What a save starts with: `bb 00 02`, a version (4 bytes), when it was made and changed (8 bytes each), its name, and
     * a list of keys with their values. Each text has its length (2 bytes) in front.
     */
    internal fun parseHeaderBytes(bytes: ByteArray): BBSaveHeaderInfo {
        if (bytes.size < 27) return BBSaveHeaderInfo(valid = false, error = "Truncated save header.")
        if (bytes[0] != 0xBB.toByte() || bytes[1] != 0.toByte()) {
            return BBSaveHeaderInfo(valid = false, error = "Not a Battle Brothers .sav file.")
        }
        val at = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        at.position(23)
        fun size(): Int = at.short.toInt() and 0xFFFF
        fun text(): String = ByteArray(size()).also(at::get).toString(Charsets.UTF_8)
        val values = HashMap<String, String>()
        try {
            text() // the name of the save
            repeat(size()) { values[text()] = text() }
        } catch (_: BufferUnderflowException) {
            return BBSaveHeaderInfo(valid = false, error = "The start of the save cannot be read.")
        }
        val mods = values["MSU.SavedModIDs"].orEmpty().split(',').filterTo(HashSet()) { it.isNotBlank() }
        if ("legendsVersion" in values) mods += ModPacks.LEGENDS.mods.first().id
        return BBSaveHeaderInfo(
            valid = true,
            companyName = values["groupname"].orEmpty(),
            day = values["days"]?.toIntOrNull() ?: 1,
            ironman = values["ironman"] == "1",
            difficulty = values["difficulty"]?.toIntOrNull() ?: -1,
            mods = mods,
            settings = "groupname" !in values && "days" !in values
        )
    }

    fun listSaves(filesDir: File): List<SaveSlotEntry> {
        val dir = primarySaveDir(filesDir)
        if (!dir.isDirectory) return emptyList()
        val files = dir.listFiles()?.filter { it.isFile }?.sortedBy { it.name.lowercase() } ?: return emptyList()
        fun backupsOf(saveName: String) = (1..KEPT_BACKUPS).mapNotNull { idx ->
            val bf = backupFile(File(dir, saveName), idx)
            if (bf.isFile) SaveBackupEntry(bf, idx, bf.length(), bf.lastModified()) else null
        }

        val live = files.filter { it.name.endsWith(".sav", ignoreCase = true) }.map { f ->
            SaveSlotEntry(
                file = f,
                fileName = f.name,
                sizeBytes = f.length(),
                lastModifiedMs = f.lastModified(),
                header = inspectSaveFile(f),
                backups = backupsOf(f.name)
            )
        }
        // Deleted slots that still have backups stay listed so the player can recover them.
        val names = live.map { it.fileName }.toSet()
        val deleted = files.mapNotNull { BACKUP_NAME.matchEntire(it.name)?.groupValues?.get(1) }
            .filter { it !in names }.distinct()
            .mapNotNull { saveName ->
                val backups = backupsOf(saveName)
                if (backups.isEmpty()) return@mapNotNull null
                SaveSlotEntry(
                    file = File(dir, saveName),
                    fileName = saveName,
                    sizeBytes = 0L,
                    lastModifiedMs = backups.maxOf { it.lastModifiedMs },
                    header = inspectSaveFile(backups.first().file),
                    backups = backups,
                    deleted = true
                )
            }
        return (live + deleted).sortedByDescending { it.lastModifiedMs }
    }

    fun latestSave(filesDir: File): SaveSlotEntry? =
        listSaves(filesDir).firstOrNull { !it.deleted }

    private fun backupFile(save: File, index: Int) = File(save.parentFile, "${save.name}.bak$index")

    /** Frees the place of the newest backup. The others move up, but only as far as the first gap. */
    private fun shiftBackups(save: File): Boolean {
        val slots = (1..KEPT_BACKUPS).map { backupFile(save, it) }
        val free = slots.indexOfFirst { !it.exists() }.let { if (it < 0) slots.lastIndex else it }
        if (slots[free].exists() && !slots[free].delete()) return false
        for (i in free downTo 1) if (!slots[i - 1].renameTo(slots[i])) return false
        return true
    }

    /** [target] gets the new content when all of it is on the disk. What it had before becomes its newest backup. */
    fun writeAtomicWithBackup(target: File, bytes: ByteArray): Boolean {
        val tmp = File(target.parentFile, "${target.name}.obs_tmp")
        return try {
            target.parentFile?.mkdirs()
            FileOutputStream(tmp).use {
                it.write(bytes)
                it.fd.sync()
            }
            if (target.isFile && !deleteSlotKeepingBackup(target)) return false
            tmp.renameTo(target).also { if (!it) backupFile(target, 1).renameTo(target) }
        } catch (_: Exception) {
            false
        } finally {
            tmp.delete()
        }
    }

    fun deleteSlotKeepingBackup(target: File): Boolean =
        target.isFile && shiftBackups(target) && target.renameTo(backupFile(target, 1))

    /** The backup and the current version change places, so that nothing is lost. */
    fun restoreBackup(backup: File, target: File): Pair<Boolean, String> {
        if (!backup.isFile) return false to "Backup file not found."
        // The header layout is only partly known, so an unreadable one does not mean a damaged file.
        if (backup.length() < 16L) return false to "Backup is empty or cut off."
        val name = backup.name
        // If this ends in the middle, it is in the list under this name.
        val moving = File(target.parentFile, target.name.dropLast(4) + ".restoring.sav")
        if (moving.exists() || !backup.renameTo(moving)) return false to "Could not restore $name"
        if (target.isFile && !deleteSlotKeepingBackup(target)) {
            moving.renameTo(backup)
            return false to "Could not restore $name"
        }
        if (!moving.renameTo(target)) return false to "Could not restore $name. It is now called ${moving.name}."
        return true to "Restored ${target.name} from $name"
    }

    fun exportSaveToUri(context: Context, saveFile: File, destUri: Uri): Pair<Boolean, String> {
        if (!saveFile.isFile) return false to "Save file is missing."
        return try {
            context.contentResolver.openOutputStream(destUri, "wt")?.use { out ->
                saveFile.inputStream().use { input -> input.copyTo(out, 1 shl 16) }
            } ?: return false to "Could not open destination."
            true to "Exported ${saveFile.name} (${saveFile.length() / 1024} KB)"
        } catch (t: Throwable) {
            false to "Export failed: ${t.message ?: t.javaClass.simpleName}"
        }
    }

    /** All saves in one zip, for a PC or another phone. */
    fun exportAllToUri(context: Context, filesDir: File, destUri: Uri): Pair<Boolean, String> {
        val saves = listSaves(filesDir).filter { !it.deleted }.map { it.file }
        if (saves.isEmpty()) return false to "No saves to export yet."
        return try {
            context.contentResolver.openOutputStream(destUri, "wt")?.use { zipSaves(saves, it) }
                ?: return false to "Could not open destination."
            true to "Exported ${saves.size} ${if (saves.size == 1) "save" else "saves"} in one zip"
        } catch (t: Throwable) {
            false to "Export failed: ${t.message ?: t.javaClass.simpleName}"
        }
    }

    internal fun zipSaves(saves: List<File>, out: OutputStream) = ZipOutputStream(out).use { zip ->
        for (save in saves) {
            zip.putNextEntry(ZipEntry(save.name).apply { time = save.lastModified() })
            save.inputStream().use { it.copyTo(zip, 1 shl 16) }
            zip.closeEntry()
        }
    }

    /**
     * The saves of a zip, in whatever folder of it they are. None of them replaces one that is here. If the zip turns
     * out to be damaged, the ones before that place stay.
     */
    internal fun importZip(
        filesDir: File, input: InputStream, freeBytes: () -> Long = { filesDir.usableSpace }
    ): Pair<Boolean, String> {
        val dir = primarySaveDir(filesDir)
        var added = 0
        val refused = ArrayList<String>()
        var stopped = ""
        try {
            // Names that are not UTF-8 say so by lacking a mark. Any bytes are a name in this character set.
            ZipInputStream(input, Charsets.ISO_8859_1).use { zip ->
                for (entry in generateSequence { zip.nextEntry }) {
                    val name = plainName(entry.name).substringAfterLast('/')
                    if (entry.isDirectory || !name.endsWith(".sav", ignoreCase = true)) continue
                    val bytes = zip.readUpTo(MAX_SAVE_BYTES + 1)
                    if (freeBytes() < bytes.size + SPARE_BYTES) {
                        stopped = " The storage is nearly full, so the rest was left out."
                        break
                    }
                    val dest = File(dir, freeName(dir, name))
                    if (bytes.size in 16..MAX_SAVE_BYTES && writeAtomicWithBackup(dest, bytes)) {
                        if (entry.time > 0L) dest.setLastModified(entry.time)
                        ++added
                    } else {
                        refused += name
                    }
                }
            }
        } catch (t: Exception) {
            stopped = " The rest of the zip cannot be read: ${t.message ?: t.javaClass.simpleName}."
        }
        val bad = (if (refused.isEmpty()) "" else " Refused: ${refused.joinToString()}.") + stopped
        return (added > 0) to (if (added > 0) "Imported $added ${if (added == 1) "save" else "saves"}.$bad" else "No save was imported from this zip.$bad")
    }

    /** Many programs write UTF-8 without saying so. What is not that stays as it was read. */
    internal fun plainName(name: String): String {
        if (name.any { it.code > 0xFF }) return name
        return runCatching {
            Charsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(name.toByteArray(Charsets.ISO_8859_1))).toString()
        }.getOrDefault(name)
    }

    fun importSaveFromUri(
        context: Context,
        srcUri: Uri,
        filesDir: File,
        targetFileName: String
    ): Pair<Boolean, String> {
        val bytes = try {
            val zipped = context.contentResolver.openInputStream(srcUri)?.use { it.read() == 'P'.code && it.read() == 'K'.code }
            if (zipped == true) {
                return context.contentResolver.openInputStream(srcUri)?.use { importZip(filesDir, it) }
                    ?: (false to "Could not read selected file.")
            }
            context.contentResolver.openInputStream(srcUri)?.use { it.readUpTo(MAX_SAVE_BYTES + 1) }
                ?: return false to "Could not read selected file."
        } catch (t: Throwable) {
            return false to "Open failed: ${t.message ?: t.javaClass.simpleName}"
        }
        if (bytes.size > MAX_SAVE_BYTES) return false to "Refused import: the file is too large for a save."
        val header = parseHeaderBytes(bytes)
        if (bytes.size < 16 || (!header.valid && !targetFileName.trim().endsWith(".sav", ignoreCase = true))) {
            return false to "Refused import: ${header.error.ifEmpty { "the file is too small." }}"
        }
        val dest = File(primarySaveDir(filesDir), freeName(primarySaveDir(filesDir), targetFileName))
        return if (writeAtomicWithBackup(dest, bytes)) {
            true to "Imported ${dest.name}"
        } else {
            false to "Failed to save ${dest.name}"
        }
    }

    private fun InputStream.readUpTo(limit: Int): ByteArray {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(1 shl 16)
        while (out.size() < limit) {
            val n = read(buf, 0, minOf(buf.size, limit - out.size()))
            if (n <= 0) break
            out.write(buf, 0, n)
        }
        return out.toByteArray()
    }

    /** A name for an imported save that no save and no backup has, in any case: for the game they are the same. */
    internal fun freeName(dir: File, wanted: String): String {
        val base = wanted.trim().replace(Regex("""[\\\\/:*?"<>|\u0000-\u001F]"""), "_")
            .let { if (it.endsWith(".sav", ignoreCase = true)) it.dropLast(4) else it }
            .trim('.', ' ').ifEmpty { "imported_company" }
        val taken = dir.list().orEmpty().map { it.lowercase().replace(Regex("""\.bak[1-3]$"""), "") }.toSet()
        return generateSequence(1) { it + 1 }
            .map { if (it == 1) "$base.sav" else "${base}_$it.sav" }
            .first { it.lowercase() !in taken }
    }

    /** When saves were last copied to the player's folder, or 0. */
    fun lastMirrorTime(context: Context): Long =
        context.getSharedPreferences(MIRROR_PREFS, Context.MODE_PRIVATE).getLong(MIRROR_TIME, 0L)

    class MirrorResult(val copied: Int, val failed: Int, val message: String)

    /** Copies new and changed saves to `<mirrorTree>/OpenBros_Saves`. Saves deleted here stay there. */
    fun syncSavesToMirror(context: Context, filesDir: File, mirrorTreeUri: Uri): MirrorResult {
        fun failure(why: String) = MirrorResult(0, 1, why)
        val savs = primarySaveDir(filesDir).listFiles()
            ?.filter { it.isFile && it.name.endsWith(".sav", ignoreCase = true) }.orEmpty()
        if (savs.isEmpty()) return MirrorResult(0, 0, "No saves to copy yet.")
        val rootDoc = DocumentFile.fromTreeUri(context, mirrorTreeUri)?.takeIf { it.canWrite() }
            ?: return failure("The folder for copies cannot be used any more. Choose it again in Options.")
        val targetDir = rootDoc.findFile(MIRROR_FOLDER)?.takeIf { it.isDirectory }
            ?: rootDoc.createDirectory(MIRROR_FOLDER)
            ?: return failure("Could not create the folder $MIRROR_FOLDER.")

        val prefs = context.getSharedPreferences(MIRROR_PREFS, Context.MODE_PRIVATE)
        val there = targetDir.listFiles().associateBy { it.name.orEmpty() } // asks the provider once, not per save
        var copied = 0
        val failed = ArrayList<String>()
        for (sav in savs) {
            val stamp = "${sav.length()}:${sav.lastModified()}"
            val old = there[sav.name]
            // Some providers do not know sizes and say 0.
            if (old != null && prefs.getString(sav.name, null) == stamp && old.length().let { it == 0L || it == sav.length() }) continue
            if (runCatching { copyToMirror(context, sav, targetDir, old, there["${sav.name}.part"]) }.getOrDefault(false)) {
                prefs.edit().putString(sav.name, stamp).apply()
                ++copied
            } else {
                prefs.edit().remove(sav.name).apply()
                failed += sav.name
            }
        }
        if (failed.isEmpty()) prefs.edit().putLong(MIRROR_TIME, System.currentTimeMillis()).apply()
        return MirrorResult(
            copied, failed.size,
            when {
                failed.isNotEmpty() -> "Could not copy ${failed.joinToString()} to your folder. Is it full?"
                copied > 0 -> "Copied $copied ${if (copied == 1) "save" else "saves"} to your folder."
                else -> "All saves are already in your folder."
            }
        )
    }

    /** Writes a new file first and only then removes the old copy. Without room for both, the old copy stays. */
    private fun copyToMirror(context: Context, sav: File, dir: DocumentFile, old: DocumentFile?, leftOver: DocumentFile?): Boolean {
        fun write(doc: DocumentFile): Boolean {
            val out = context.contentResolver.openOutputStream(doc.uri, "wt") ?: return false
            out.use { sav.inputStream().use { input -> input.copyTo(it, 1 shl 16) } }
            return doc.length().let { it == 0L || it == sav.length() }
        }
        // With no other copy there, one that could not get its name the last time is all there is.
        if (old != null) leftOver?.delete()
        val part = dir.createFile("application/octet-stream", "${sav.name}.part")
        val whole = part != null && runCatching { write(part) }.getOrDefault(false)
        if (!whole) part?.delete()
        if (old != null && (!whole || !old.delete())) {
            part?.delete()
            return false
        }
        // A provider that cannot rename gets a second copy under the right name.
        val named = whole && runCatching { part!!.renameTo(sav.name) }.getOrDefault(false)
        val done = named || runCatching {
            val doc = dir.createFile("application/octet-stream", sav.name)
            doc != null && (write(doc) || run { doc.delete(); false })
        }.getOrDefault(false)
        if (done) {
            if (!named) part?.delete()
            if (old == null) leftOver?.delete()
        }
        return done
    }

    fun backupBytesUsed(filesDir: File): Long {
        val dir = primarySaveDir(filesDir)
        if (!dir.isDirectory) return 0L
        return dir.walkTopDown()
            .filter { it.isFile && Regex("""\.sav\.bak[1-3]$""", RegexOption.IGNORE_CASE).containsMatchIn(it.name) }
            .sumOf { it.length() }
    }

    fun clearAllBackups(filesDir: File): Int {
        val dir = primarySaveDir(filesDir)
        if (!dir.isDirectory) return 0
        var removed = 0
        for (f in dir.walkTopDown()) {
            if (f.isFile && Regex("""\.sav\.bak[1-3]$""", RegexOption.IGNORE_CASE).containsMatchIn(f.name)) {
                if (f.delete()) ++removed
            }
        }
        return removed
    }
}
