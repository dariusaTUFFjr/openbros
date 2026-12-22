package org.openbros.android.launcher

import android.content.Context
import android.net.Uri
import androidx.documentfile.provider.DocumentFile
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

data class BBSaveHeaderInfo(
    val valid: Boolean,
    val companyName: String = "",
    val scenarioName: String = "",
    val day: Int = 1,
    val ironman: Boolean = false,
    val saveVersion: Int = 0,
    val error: String = ""
)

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
    private const val BB_MAGIC = 0xBA5EBA11.toInt()
    private const val MIRROR_PREFS = "openbros_save_mirror_sync"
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
            val maxRead = file.length().coerceAtMost(4096L).toInt()
            val bytes = ByteArray(maxRead)
            file.inputStream().use { input -> input.read(bytes) }
            parseHeaderBytes(bytes)
        }.getOrElse { t ->
            BBSaveHeaderInfo(valid = false, error = t.message ?: "Unable to read save.")
        }
    }

    internal fun parseHeaderBytes(bytes: ByteArray): BBSaveHeaderInfo {
        if (bytes.size < 16) return BBSaveHeaderInfo(valid = false, error = "Truncated save header.")
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val first = bb.int
        val saveVer: Int = when {
            first == BB_MAGIC -> bb.int
            first in 40..120 -> first
            else -> return BBSaveHeaderInfo(valid = false, error = "Not a Battle Brothers .sav file.")
        }

        fun readU16Str(): String? {
            if (bb.remaining() < 2) return null
            val len = bb.short.toInt() and 0xFFFF
            if (len <= 0 || len > 256 || bb.remaining() < len) return null
            val buf = ByteArray(len)
            bb.get(buf)
            return String(buf, Charsets.UTF_8).trimEnd('\u0000')
        }

        val company = readU16Str() ?: ""
        var day = 1
        var ironman = false
        var scenario = ""
        if (company.isNotEmpty()) {
            if (bb.remaining() >= 4) {
                val candidateDay = bb.int
                if (candidateDay in 1..100000) day = candidateDay
            }
            if (bb.remaining() >= 1) {
                val b = bb.get().toInt() and 0xFF
                if (b == 0 || b == 1) ironman = (b == 1)
            }
            scenario = readU16Str() ?: ""
        }
        return BBSaveHeaderInfo(
            valid = true,
            companyName = company,
            scenarioName = scenario,
            day = day,
            ironman = ironman,
            saveVersion = saveVer
        )
    }

    fun listSaves(filesDir: File): List<SaveSlotEntry> {
        val dir = primarySaveDir(filesDir)
        if (!dir.isDirectory) return emptyList()
        val files = dir.listFiles()?.filter { it.isFile }?.sortedBy { it.name.lowercase() } ?: return emptyList()
        val seen = LinkedHashMap<String, SaveSlotEntry>()

        for (f in files) {
            val lower = f.name.lowercase()
            if (!lower.endsWith(".sav")) continue
            val backups = (1..3).mapNotNull { idx ->
                val bf = File(dir, "${f.name}.bak$idx")
                if (bf.isFile) SaveBackupEntry(bf, idx, bf.length(), bf.lastModified()) else null
            }
            seen[lower] = SaveSlotEntry(
                file = f,
                fileName = f.name,
                sizeBytes = f.length(),
                lastModifiedMs = f.lastModified(),
                header = inspectSaveFile(f),
                backups = backups
            )
        }

        // Deleted slots that still retain crash backups stay listed so the player can recover them.
        for (f in files) {
            val m = BACKUP_NAME.matchEntire(f.name) ?: continue
            val saveName = m.groupValues[1]
            val lower = saveName.lowercase()
            if (seen.containsKey(lower)) continue
            val backups = (1..3).mapNotNull { idx ->
                val bf = File(dir, "$saveName.bak$idx")
                if (bf.isFile) SaveBackupEntry(bf, idx, bf.length(), bf.lastModified()) else null
            }
            if (backups.isEmpty()) continue
            val newest = backups.first()
            seen[lower] = SaveSlotEntry(
                file = File(dir, saveName),
                fileName = saveName,
                sizeBytes = 0L,
                lastModifiedMs = backups.maxOf { it.lastModifiedMs },
                header = inspectSaveFile(newest.file),
                backups = backups,
                deleted = true
            )
        }
        return seen.values.sortedByDescending { it.lastModifiedMs }
    }

    fun latestSave(filesDir: File): SaveSlotEntry? =
        listSaves(filesDir).firstOrNull { !it.deleted }

    fun writeAtomicWithBackup(target: File, bytes: ByteArray): Boolean {
        return try {
            target.parentFile?.mkdirs()
            val tmp = File(target.parentFile, "${target.name}.obs_tmp")
            tmp.writeBytes(bytes)
            if (target.isFile) {
                val b1 = File(target.parentFile, "${target.name}.bak1")
                val b2 = File(target.parentFile, "${target.name}.bak2")
                val b3 = File(target.parentFile, "${target.name}.bak3")
                if (b3.exists()) b3.delete()
                if (b2.exists()) b2.renameTo(b3)
                if (b1.exists()) b1.renameTo(b2)
                target.renameTo(b1)
            }
            if (!tmp.renameTo(target)) {
                tmp.copyTo(target, overwrite = true)
                tmp.delete()
            }
            true
        } catch (_: Throwable) {
            false
        }
    }

    fun deleteSlotKeepingBackup(target: File): Boolean {
        if (!target.isFile) return false
        return try {
            val b1 = File(target.parentFile, "${target.name}.bak1")
            val b2 = File(target.parentFile, "${target.name}.bak2")
            val b3 = File(target.parentFile, "${target.name}.bak3")
            if (b3.exists()) b3.delete()
            if (b2.exists()) b2.renameTo(b3)
            if (b1.exists()) b1.renameTo(b2)
            target.renameTo(b1) || run {
                target.copyTo(b1, overwrite = true)
                target.delete()
            }
        } catch (_: Throwable) {
            false
        }
    }

    fun restoreBackup(backup: File, target: File): Pair<Boolean, String> {
        if (!backup.isFile) return false to "Backup file not found."
        val header = inspectSaveFile(backup)
        // The header layout is only partly known, so an unreadable one does not mean a damaged file.
        if (!header.valid && backup.length() < 16L) return false to "Backup is empty or cut off."
        val bytes = runCatching { backup.readBytes() }
            .getOrElse { return false to "Failed to read backup: ${it.message}" }
        return if (writeAtomicWithBackup(target, bytes)) {
            true to "Restored ${target.name} from ${backup.name}"
        } else {
            false to "Failed to write ${target.name}"
        }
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

    fun importSaveFromUri(
        context: Context,
        srcUri: Uri,
        filesDir: File,
        targetFileName: String
    ): Pair<Boolean, String> {
        val bytes = try {
            context.contentResolver.openInputStream(srcUri)?.use { it.readBytes() }
                ?: return false to "Could not read selected file."
        } catch (t: Throwable) {
            return false to "Open failed: ${t.message ?: t.javaClass.simpleName}"
        }
        val header = parseHeaderBytes(bytes)
        if (bytes.size < 16 || (!header.valid && !targetFileName.trim().endsWith(".sav", ignoreCase = true))) {
            return false to "Refused import: ${header.error.ifEmpty { "the file is too small." }}"
        }
        val safeName = targetFileName.trim().replace(Regex("""[\\\\/:*?"<>|]"""), "_").ifEmpty { "imported_company.sav" }.let {
            if (it.lowercase().endsWith(".sav")) it else "$it.sav"
        }
        val dest = File(primarySaveDir(filesDir), safeName)
        return if (writeAtomicWithBackup(dest, bytes)) {
            true to "Imported $safeName"
        } else {
            false to "Failed to save $safeName"
        }
    }

    /**
     * Auto-Sync SAF Save Mirror: copies changed Battle Brothers `.sav` files to
     * `<mirrorTree>/OpenBros_Saves/<name>.sav`.
     */
    fun syncSavesToMirror(context: Context, filesDir: File, mirrorTreeUri: Uri): Pair<Int, String> {
        val saveDir = primarySaveDir(filesDir)
        if (!saveDir.isDirectory) return 0 to "No saves yet."
        val rootDoc = DocumentFile.fromTreeUri(context, mirrorTreeUri)
            ?: return 0 to "Mirror folder permission missing."
        val targetDir = rootDoc.findFile("OpenBros_Saves")?.takeIf { it.isDirectory }
            ?: rootDoc.createDirectory("OpenBros_Saves")
            ?: return 0 to "Could not create OpenBros_Saves folder."

        val prefs = context.getSharedPreferences(MIRROR_PREFS, Context.MODE_PRIVATE)
        var synced = 0
        val savs = saveDir.listFiles()?.filter { it.isFile && it.name.lowercase().endsWith(".sav") }
            ?: emptyList()
        for (sav in savs) {
            val stamp = "${sav.length()}:${sav.lastModified()}"
            if (prefs.getString(sav.name, null) == stamp) continue
            val existing = targetDir.findFile(sav.name)
            val doc = existing ?: targetDir.createFile("application/octet-stream", sav.name) ?: continue
            val ok = runCatching {
                context.contentResolver.openOutputStream(doc.uri, "wt")?.use { out ->
                    sav.inputStream().use { input -> input.copyTo(out, 1 shl 16) }
                }
                true
            }.getOrDefault(false)
            if (ok) {
                prefs.edit().putString(sav.name, stamp).apply()
                ++synced
            }
        }
        return synced to if (synced > 0) "Synced $synced save(s) to mirror." else "Save mirror is up to date."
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
