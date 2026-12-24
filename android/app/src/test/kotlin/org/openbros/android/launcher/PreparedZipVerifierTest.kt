package org.openbros.android.launcher

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class PreparedZipVerifierTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val soDir by lazy { File(folder.root, "cache/arm64_so") }
    private val game = PreparedZipVerifier.REQUIRED_SOURCE_BINARIES.associateWith { "a".repeat(64) }
    private val parts = mapOf("batch_bb_O1_0.so" to "code of the game", "batch_msvcp140_O1_0.so" to "more code")

    private fun zip(inZip: Map<String, String> = parts, inManifest: Map<String, String> = parts): ByteArrayInputStream {
        val manifest = JSONObject()
            .put("format", 1)
            .put("source_binaries", JSONObject(game))
            .put("files", JSONObject(inManifest.mapValues { PreparedZipVerifier.sha256Hex(it.value.toByteArray()) }))
        val out = ByteArrayOutputStream()
        ZipOutputStream(out).use { zip ->
            for ((name, text) in inZip + ("manifest.json" to manifest.toString())) {
                zip.putNextEntry(ZipEntry(name))
                zip.write(text.toByteArray())
            }
        }
        return ByteArrayInputStream(out.toByteArray())
    }

    private fun import(zip: ByteArrayInputStream, hashes: Map<String, String> = game, cancelled: Boolean = false) =
        PreparedZipVerifier.verifyAndExtract(zip, soDir, hashes, isCancelled = { cancelled })

    @Test
    fun replacesTheWholeOldSet() {
        soDir.mkdirs()
        File(soDir, "batch_bb_O1_7.so").writeText("old")
        File(soDir.parentFile, "zip_staging_1").mkdirs() // of an import that was cut off
        val result = import(zip())
        assertEquals("", result.error)
        assertEquals(2, result.partsImported)
        assertEquals(parts.keys, soDir.list()!!.toSet())
        assertEquals(listOf("arm64_so"), soDir.parentFile!!.list()!!.toList())
    }

    @Test
    fun refusesWhatDoesNotFitAndKeepsTheOldSet() {
        assertTrue(import(zip()).ok)
        val changed = parts + ("batch_bb_O1_0.so" to "something else")
        assertFalse(import(zip(inZip = changed)).ok)
        assertFalse(import(zip(inZip = parts - "batch_bb_O1_0.so")).ok)
        assertFalse(import(zip(inZip = parts + ("batch_bb_O1_1.so" to "not in the list"))).ok)
        assertFalse(import(zip(), hashes = game + ("battlebrothers.exe" to "b".repeat(64))).ok)
        assertFalse(import(zip(), cancelled = true).ok)
        assertEquals("code of the game", File(soDir, "batch_bb_O1_0.so").readText())
    }
}
