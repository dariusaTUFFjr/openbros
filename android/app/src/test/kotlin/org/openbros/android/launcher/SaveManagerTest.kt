package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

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
}
