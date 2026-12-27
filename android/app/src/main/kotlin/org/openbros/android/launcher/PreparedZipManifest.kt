package org.openbros.android.launcher

import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.security.MessageDigest
import java.util.Locale
import java.util.zip.ZipInputStream

data class PreparedZipManifest(
    val formatVersion: Int,
    val createdUtc: String,
    val translatorFingerprint: String,
    val sourceBinaryHashes: Map<String, String>,
    val files: Map<String, String>
)

data class PreparedZipImportResult(
    val ok: Boolean,
    val partsImported: Int = 0,
    val error: String = "",
    val pgoSha256: String = ""
)

/**
 * Verifies and extracts PC-prepared `openbros-prepared*.zip` archives (ported from OpenWSE2
 * `PreparedZipManifest.kt` and adapted for Battle Brothers' 3 PE32 binaries: `BattleBrothers.exe`,
 * `msvcp140.dll`, and `vcruntime140.dll`).
 *
 * Every `.so`, `.key`, and optional `obs_pgo.txt` MUST match its SHA-256 hash in `manifest.json`
 * before any file is atomically moved into app-private ARM64 cache storage.
 */
object PreparedZipVerifier {
    const val MANIFEST_NAME = "manifest.json"
    const val PGO_PROFILE_NAME = "obs_pgo.txt"

    val REQUIRED_SOURCE_BINARIES: Set<String> = setOf(
        "battlebrothers.exe",
        "msvcp140.dll",
        "vcruntime140.dll"
    )

    private val PREPARED_PART = Regex(
        """(batch_(bb|msvcp140|vcruntime140)_O\d+_\d+\.so|(bb_exe|msvcp140|vcruntime140)_(w|hot_)\d+\.(so|key))"""
    )

    fun parseManifest(rawJson: String): PreparedZipManifest? {
        return try {
            val obj = JSONObject(rawJson)
            val fmt = obj.optInt("format", 0)
            if (fmt != 1) return null

            val srcObj = obj.optJSONObject("source_binaries") ?: return null
            val sourceHashes = LinkedHashMap<String, String>()
            val srcKeys = srcObj.keys()
            while (srcKeys.hasNext()) {
                val raw = srcKeys.next()
                val k = raw.trim().lowercase(Locale.US)
                val hex = srcObj.optString(raw, "").trim().lowercase(Locale.US)
                if (!isSha256Hex(hex)) return null
                sourceHashes[k] = hex
            }
            if (!REQUIRED_SOURCE_BINARIES.all { sourceHashes.containsKey(it) }) return null

            val filesObj = obj.optJSONObject("files") ?: return null
            val files = LinkedHashMap<String, String>()
            val fk = filesObj.keys()
            while (fk.hasNext()) {
                val key = fk.next()
                val hex = filesObj.optString(key, "").trim().lowercase(Locale.US)
                if (!isSha256Hex(hex)) return null
                files[key.substringAfterLast('/').substringAfterLast('\\')] = hex
            }
            if (files.isEmpty()) return null

            PreparedZipManifest(
                formatVersion = fmt,
                createdUtc = obj.optString("created_utc", ""),
                translatorFingerprint = obj.optString("translator_fingerprint", ""),
                sourceBinaryHashes = sourceHashes,
                files = files
            )
        } catch (_: Throwable) {
            null
        }
    }

    /** Hashes of the game files on this device, or null if they are not all here yet. */
    fun installedSourceHashes(installDir: File): Map<String, String>? {
        val files = File(installDir, "win32").listFiles()
            ?.filter { it.isFile && it.name.lowercase(Locale.US) in REQUIRED_SOURCE_BINARIES } ?: return null
        if (files.size < REQUIRED_SOURCE_BINARIES.size) return null
        return files.associate { f ->
            val md = MessageDigest.getInstance("SHA-256")
            f.inputStream().use { input ->
                val buf = ByteArray(1 shl 16)
                while (true) {
                    val n = input.read(buf)
                    if (n <= 0) break
                    md.update(buf, 0, n)
                }
            }
            f.name.lowercase(Locale.US) to digestHex(md.digest())
        }
    }

    /** Is there while the parts are replaced: until that is done, they may be of two sets. */
    private fun unfinished(soDir: File) = File(soDir, "unfinished")

    fun partsIn(soDir: File): Int =
        if (unfinished(soDir).exists()) 0 else soDir.listFiles()?.count { it.isFile && it.name.endsWith(".so") } ?: 0

    /** Takes the old parts away. [putParts] puts the new ones in their place; without all of them the game is not prepared. */
    fun replaceParts(soDir: File, putParts: () -> Boolean): Boolean {
        soDir.mkdirs()
        val mark = unfinished(soDir)
        mark.createNewFile()
        removeParts(soDir)
        if (!putParts()) {
            removeParts(soDir)
            return false
        }
        return mark.delete()
    }

    /** What a zip says about its sizes can be wrong, so no more than this much of it is taken. */
    private const val MAX_NOTE = 16 * 1024 * 1024
    private const val MAX_TOTAL = 3L * 1024 * 1024 * 1024

    private fun InputStream.small(): ByteArray {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(1 shl 14)
        while (true) {
            val n = read(buf)
            if (n < 0) return out.toByteArray()
            out.write(buf, 0, n)
            if (out.size() > MAX_NOTE) throw IOException("A file in the zip is far too large.")
        }
    }

    fun removeParts(soDir: File) {
        soDir.listFiles()?.filter { PREPARED_PART.matches(it.name) }?.forEach { it.delete() }
    }

    fun sha256Hex(bytes: ByteArray): String = digestHex(MessageDigest.getInstance("SHA-256").digest(bytes))

    fun verifyAndExtract(
        zipStream: InputStream,
        soDir: File,
        expectedSourceHashes: Map<String, String>? = null,
        isCancelled: () -> Boolean = { false },
        onProgress: (parts: Int) -> Unit = {},
        pgoProfileDest: File? = null
    ): PreparedZipImportResult {
        soDir.mkdirs()
        // Of an import that was cut off.
        soDir.parentFile?.listFiles()?.filter { it.name.startsWith("zip_staging_") }?.forEach { it.deleteRecursively() }
        val stagingDir = File(soDir.parentFile ?: soDir, "zip_staging_${System.nanoTime()}").apply { mkdirs() }
        var manifest: PreparedZipManifest? = null
        val extractedHashes = HashMap<String, String>()
        val stagedParts = HashMap<String, File>()
        val stagedKeys = HashMap<String, ByteArray>()
        var stagedPgoBytes: ByteArray? = null
        var total = 0L

        try {
            ZipInputStream(zipStream.buffered(1 shl 16)).use { zip ->
                val buf = ByteArray(1 shl 16)
                while (true) {
                    if (isCancelled()) return PreparedZipImportResult(ok = false, error = "Import cancelled.")
                    val entry = zip.nextEntry ?: break
                    if (entry.isDirectory) continue
                    val name = entry.name.substringAfterLast('/').substringAfterLast('\\')
                    if (name == MANIFEST_NAME) {
                        manifest = parseManifest(zip.small().toString(Charsets.UTF_8).removePrefix("\uFEFF"))
                            ?: return PreparedZipImportResult(ok = false, error = "Invalid manifest.json in PC zip.")
                        continue
                    }
                    if (name == PGO_PROFILE_NAME) {
                        val bytes = zip.small()
                        extractedHashes[name] = sha256Hex(bytes)
                        stagedPgoBytes = bytes
                        continue
                    }
                    if (!PREPARED_PART.matches(name)) continue
                    val md = MessageDigest.getInstance("SHA-256")
                    if (name.endsWith(".key")) {
                        val keyBytes = zip.small()
                        md.update(keyBytes)
                        extractedHashes[name] = digestHex(md.digest())
                        stagedKeys[name.substringBeforeLast('.')] = keyBytes
                    } else {
                        val staged = File(stagingDir, name)
                        staged.outputStream().use { out ->
                            while (true) {
                                val r = zip.read(buf)
                                if (r <= 0) break
                                if (isCancelled()) return PreparedZipImportResult(ok = false, error = "Import cancelled.")
                                md.update(buf, 0, r)
                                out.write(buf, 0, r)
                                total += r
                                if (total > MAX_TOTAL) throw IOException("The zip is far too large.")
                            }
                        }
                        extractedHashes[name] = digestHex(md.digest())
                        stagedParts[name.substringBeforeLast('.')] = staged
                    }
                }
            }

            val parsed = manifest ?: return PreparedZipImportResult(
                ok = false,
                error = "Refused PC zip: missing manifest.json. Re-run tools/prepare_for_phone.ps1."
            )

            if (expectedSourceHashes != null) {
                for (bin in REQUIRED_SOURCE_BINARIES) {
                    val want = expectedSourceHashes[bin] ?: continue
                    val got = parsed.sourceBinaryHashes[bin]
                    if (got == null || !got.equals(want, ignoreCase = true)) {
                        return PreparedZipImportResult(
                            ok = false,
                            error = "PC zip was built for a different '$bin' binary. Re-run prepare_for_phone.ps1."
                        )
                    }
                }
            }

            for ((fileName, actualHash) in extractedHashes) {
                val expectedHash = parsed.files[fileName]
                    ?: return PreparedZipImportResult(ok = false, error = "Unexpected file '$fileName' not in manifest.json.")
                if (!expectedHash.equals(actualHash, ignoreCase = true)) {
                    return PreparedZipImportResult(ok = false, error = "SHA-256 mismatch for '$fileName'.")
                }
            }
            for (expectedName in parsed.files.keys) {
                if (!extractedHashes.containsKey(expectedName)) {
                    return PreparedZipImportResult(ok = false, error = "Manifest file '$expectedName' missing from zip.")
                }
            }

            if (stagedParts.isEmpty()) {
                return PreparedZipImportResult(ok = false, error = "This zip holds no translated code. Re-run prepare_for_phone.")
            }
            if (isCancelled()) return PreparedZipImportResult(ok = false, error = "Import cancelled.")
            // Everything is verified: the old set goes first, or parts of two versions would mix.
            var committed = 0
            val all = replaceParts(soDir) {
                stagedParts.all { (part, stagedSo) ->
                    val destSo = File(soDir, "$part.so")
                    if (!stagedSo.renameTo(destSo)) stagedSo.copyTo(destSo, overwrite = true)
                    destSo.setReadable(true, false)
                    destSo.setExecutable(true, false)
                    stagedKeys[part]?.let { File(soDir, "$part.key").writeBytes(it) }
                    if (++committed % 5 == 0) onProgress(committed)
                    true
                }
            }
            if (!all) return PreparedZipImportResult(ok = false, error = "The parts could not be stored.")
            if (stagedPgoBytes != null && pgoProfileDest != null) {
                pgoProfileDest.parentFile?.mkdirs()
                pgoProfileDest.writeBytes(stagedPgoBytes!!)
            }
            onProgress(committed)
            return PreparedZipImportResult(
                ok = true,
                partsImported = committed,
                pgoSha256 = extractedHashes[PGO_PROFILE_NAME].orEmpty()
            )
        } catch (t: Throwable) {
            return PreparedZipImportResult(ok = false, error = t.message ?: t.javaClass.simpleName)
        } finally {
            stagingDir.deleteRecursively()
        }
    }

    private fun isSha256Hex(s: String): Boolean =
        s.length == 64 && s.all { c -> c in '0'..'9' || c in 'a'..'f' }

    private fun digestHex(digest: ByteArray): String {
        val sb = StringBuilder(64)
        for (b in digest) sb.append(String.format(Locale.US, "%02x", b))
        return sb.toString()
    }
}
