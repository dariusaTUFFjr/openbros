package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class SaveManagerTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val dir: File by lazy { SaveManager.primarySaveDir(folder.root).apply { mkdirs() } }
    private fun save(name: String = "company.sav") = File(dir, name)
    private fun content(state: String) = state.padEnd(32, '.')
    private fun write(file: File, state: String) = file.writeText(content(state))

    /** The save and its backups, newest first, by the word each starts with. */
    private fun states(file: File = save()) =
        (listOf(file) + (1..3).map { File(dir, "${file.name}.bak$it") }).map { if (it.isFile) it.readText().trimEnd('.') else "-" }

    @Test
    fun writingKeepsThreeOlderStates() {
        for (state in listOf("one", "two", "three", "four", "five")) {
            assertTrue(SaveManager.writeAtomicWithBackup(save(), content(state).toByteArray()))
        }
        assertEquals(listOf("five", "four", "three", "two"), states())
        assertEquals(4, dir.list()!!.size)
    }

    @Test
    fun backupsMoveOnlyUpToTheFirstGap() {
        write(save(), "now")
        write(save("company.sav.bak1"), "one")
        write(save("company.sav.bak3"), "three")
        assertTrue(SaveManager.writeAtomicWithBackup(save(), content("new").toByteArray()))
        assertEquals(listOf("new", "now", "one", "three"), states())
    }

    @Test
    fun restoringLosesNothing() {
        for (index in 1..3) {
            write(save(), "now")
            for (i in 1..3) write(save("company.sav.bak$i"), "old$i")
            assertTrue(SaveManager.restoreBackup(save("company.sav.bak$index"), save()).first)
            assertEquals("old$index", states().first())
            assertEquals(setOf("now", "old1", "old2", "old3"), states().toSet())
            assertEquals("now", states()[1])
        }
    }

    @Test
    fun aDeletedSaveComesBack() {
        write(save(), "now")
        assertTrue(SaveManager.deleteSlotKeepingBackup(save()))
        val slot = SaveManager.listSaves(folder.root).single()
        assertTrue(slot.deleted)
        assertTrue(SaveManager.restoreBackup(slot.backups.single().file, slot.file).first)
        assertEquals(listOf("now", "-", "-", "-"), states())
    }

    @Test
    fun aCutOffBackupIsRefused() {
        write(save(), "now")
        save("company.sav.bak1").writeText("short")
        assertFalse(SaveManager.restoreBackup(save("company.sav.bak1"), save()).first)
        assertEquals("now", states().first())
    }

    @Test
    fun savesThatDifferInCaseAreBothListed() {
        write(save("Bears.sav"), "a")
        write(save("bears.sav"), "b")
        if (dir.list()!!.size == 2) { // not on a file system that takes them for one
            assertEquals(setOf("Bears.sav", "bears.sav"), SaveManager.listSaves(folder.root).map { it.fileName }.toSet())
        }
    }

    @Test
    fun anImportNeverTakesTheNameOfAnotherSave() {
        assertEquals("Bears.sav", SaveManager.freeName(dir, "Bears.sav"))
        write(save("bears.sav"), "a")
        write(save("bears_2.sav.bak1"), "b")
        assertEquals("Bears_3.sav", SaveManager.freeName(dir, "Bears.sav"))
        assertEquals("a_b_c_.sav", SaveManager.freeName(dir, "a/b\\c?.SAV"))
        assertEquals("imported_company.sav", SaveManager.freeName(dir, "..sav"))
    }

    /** The start of a save as the game writes it. */
    private fun header(vararg values: Pair<String, String>): ByteArray {
        val out = ByteArrayOutputStream()
        fun number(v: Long, bytes: Int) = repeat(bytes) { out.write((v shr (8 * it)).toInt() and 0xFF) }
        fun text(s: String) = s.toByteArray().let { number(it.size.toLong(), 2); out.write(it) }
        out.write(byteArrayOf(0xBB.toByte(), 0, 2))
        number(65, 4)
        number(1_798_122_590, 8)
        number(1_798_122_590, 8)
        text("bears")
        number(values.size.toLong(), 2)
        for ((k, v) in values) { text(k); text(v) }
        out.write(ByteArray(40))
        return out.toByteArray()
    }

    @Test
    fun theHeaderTellsCompanyDayAndMods() {
        val info = SaveManager.parseHeaderBytes(
            header(
                "MSU.SavedModIDs" to "vanilla,dlc_unhold,mod_legends,mod_legends_assets,mod_msu,mod_modern_hooks",
                "days" to "12", "difficulty" to "2", "groupname" to "Bären", "ironman" to "1"
            )
        )
        assertTrue(info.valid)
        assertEquals("Bären", info.companyName)
        assertEquals(12, info.day)
        assertEquals(2, info.difficulty)
        assertTrue(info.ironman)
        assertEquals("Legends", info.profile)
    }

    @Test
    fun aSaveBelongsToTheProfileWithItsMods() {
        fun profile(ids: String) = SaveManager.parseHeaderBytes(header("MSU.SavedModIDs" to ids)).profile
        assertEquals("Vanilla", SaveManager.parseHeaderBytes(header("days" to "1")).profile)
        assertEquals("Vanilla", profile("vanilla,dlc_desert"))
        assertEquals("Reforged", profile("mod_reforged,mod_reforged_assets,mod_msu,mod_upd,dlc_desert"))
        assertEquals("Custom", profile("mod_reforged,mod_reforged_assets,mod_msu,mod_other"))
        assertEquals("Custom", profile("mod_msu"))
        assertEquals("Legends", SaveManager.parseHeaderBytes(header("legendsVersion" to "19")).profile)
    }

    @Test
    fun aDamagedHeaderIsNoCrash() {
        val whole = header("days" to "12", "groupname" to "Bears")
        assertFalse(SaveManager.parseHeaderBytes(whole).settings)
        assertTrue(SaveManager.parseHeaderBytes(header("version" to "1")).settings)
        for (size in 0 until whole.size - 40) assertFalse(SaveManager.parseHeaderBytes(whole.copyOf(size)).valid)
        assertFalse(SaveManager.parseHeaderBytes(ByteArray(100) { 0x41 }).valid)
    }

    @Test
    fun allSavesGoIntoAZipAndComeBack() {
        val a = header("days" to "1")
        val b = header("days" to "2")
        save("a.sav").writeBytes(a)
        save("b.sav").writeBytes(b)
        val zip = ByteArrayOutputStream()
        SaveManager.zipSaves(listOf(save("a.sav"), save("b.sav")), zip)
        save("b.sav").delete()
        assertTrue(SaveManager.importZip(folder.root, zip.toByteArray().inputStream()).first)
        assertEquals(setOf("a.sav", "a_2.sav", "b.sav"), dir.list()!!.toSet()) // the one that is here stays
        assertTrue(save("a_2.sav").readBytes().contentEquals(a))
        assertTrue(save("b.sav").readBytes().contentEquals(b))
    }

    @Test
    fun aZipCannotWriteAnywhereElse() {
        val zip = ByteArrayOutputStream()
        ZipOutputStream(zip).use {
            for (name in listOf("../../evil.sav", "folder/good.sav", "readme.txt", "bad.sav")) {
                it.putNextEntry(ZipEntry(name))
                it.write(if (name == "bad.sav") ByteArray(5) else header("days" to "3"))
            }
        }
        val (ok, text) = SaveManager.importZip(folder.root, zip.toByteArray().inputStream())
        assertTrue(ok)
        assertTrue(text, text.contains("bad.sav"))
        assertEquals(setOf("evil.sav", "good.sav"), dir.list()!!.toSet())
    }

    @Test
    fun importedSavesKeepTheirDates() {
        save("a.sav").writeBytes(header("days" to "1"))
        save("a.sav").setLastModified(1_600_000_000_000)
        val zip = ByteArrayOutputStream()
        SaveManager.zipSaves(listOf(save("a.sav")), zip)
        save("a.sav").delete()
        assertTrue(SaveManager.importZip(folder.root, zip.toByteArray().inputStream()).first)
        assertEquals(1_600_000_000_000, save("a.sav").lastModified())
    }

    @Test
    fun aDamagedZipKeepsWhatCameBefore() {
        val noise = ByteArray(200_000).also { java.util.Random(1).nextBytes(it) }
        for (name in listOf("a.sav", "b.sav")) save(name).writeBytes(header("days" to "1") + noise)
        val zip = ByteArrayOutputStream()
        SaveManager.zipSaves(listOf(save("a.sav"), save("b.sav")), zip)
        save("a.sav").delete()
        save("b.sav").delete()
        val (ok, text) = SaveManager.importZip(folder.root, zip.toByteArray().copyOf(zip.size() - 100_000).inputStream())
        assertTrue(ok)
        assertTrue(text, text.contains("Imported 1 save. The rest"))
        assertEquals(listOf("a.sav"), dir.list()!!.toList())
    }

    @Test
    fun aZipDoesNotFillTheStorage() {
        save("a.sav").writeBytes(header("days" to "1"))
        val zip = ByteArrayOutputStream()
        SaveManager.zipSaves(listOf(save("a.sav")), zip)
        assertFalse(SaveManager.importZip(folder.root, zip.toByteArray().inputStream()) { 1000L }.first)
        assertEquals(listOf("a.sav"), dir.list()!!.toList())
    }

    @Test
    fun aVeryLongListOfModsIsReadToo() {
        save("long.sav").writeBytes(header("MSU.SavedModIDs" to (1..3000).joinToString(",") { "mod_$it" }, "days" to "7"))
        assertEquals(7, SaveManager.inspectSaveFile(save("long.sav")).day)
    }

    @Test
    fun theEditorIsNoModOfThePlayer() {
        val install = File(folder.root, "install")
        val data = File(install, "data").apply { mkdirs() }
        File(data, "mine.zip").writeBytes(byteArrayOf(1))
        EditorFiles.install(install, "local a = 1;".toByteArray())
        val zip = File(data, EditorFiles.ZIP)
        val first = zip.readBytes()
        EditorFiles.install(install, "local a = 1;".toByteArray())
        assertTrue(first.contentEquals(zip.readBytes()))
        assertEquals(setOf("mine.zip", EditorFiles.ZIP), data.list()!!.toSet())
        assertEquals(listOf("data/mine.zip"), BBModManager.computeEffectiveHideList(install, folder.root, "Vanilla"))
        assertEquals(listOf("mine.zip"), BBModManager.scanMods(install, folder.root, "Custom").map { it.fileName })
    }
}
