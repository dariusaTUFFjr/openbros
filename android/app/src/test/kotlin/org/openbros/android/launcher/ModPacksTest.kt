package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class ModPacksTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val files: File by lazy { File(folder.root, "files").apply { mkdirs() } }
    private val install: File by lazy { File(folder.root, "install").apply { File(this, "data").mkdirs() } }

    private fun zip(name: String, script: String) {
        ZipOutputStream(File(install, "data/$name").outputStream()).use {
            it.putNextEntry(ZipEntry("scripts/!mods_preload/$script"))
            it.closeEntry()
        }
    }

    private fun legends() {
        zip("mod_legends-20.0.10.zip", "register_legends.nut")
        zip("mod_legends-assets.zip", "mod_legends_assets.nut")
        zip("MSU-479-1-9-0-1750000000.zip", "msu.nut") // as Nexus names it
        zip("mod_modern_hooks.zip", "mod_modern_hooks.nut")
    }

    private fun mods(profile: String) = BBModManager.scanMods(install, files, profile)
    private fun on(profile: String) = mods(profile).filter { it.enabled }.map { it.fileName }.toSet()
    private fun allDlcs() = (1..10).map { BBDlcStatus("data_%03d.dat".format(it), "$it", true, 1) }

    @Test
    fun aPresetHasJustItsOwnModsOn() {
        legends()
        zip("mod_reforged_core.zip", "mod_reforged.nut")
        zip("mod_other.zip", "other.nut")
        assertEquals(
            setOf("mod_legends-20.0.10.zip", "mod_legends-assets.zip", "MSU-479-1-9-0-1750000000.zip", "mod_modern_hooks.zip"),
            on("Legends"),
        )
        assertEquals(setOf("mod_reforged_core.zip", "MSU-479-1-9-0-1750000000.zip", "mod_modern_hooks.zip"), on("Reforged"))
        assertEquals(emptySet<String>(), on("Vanilla"))
        assertEquals(6, on("Custom").size)
        assertEquals(2, ModPacks.active(mods("Custom")).size)
    }

    @Test
    fun namesHaveNoVersions() {
        legends()
        assertEquals(
            setOf("Legends", "Legends Assets", "Modding Standards & Utilities (MSU)", "Modern Hooks"),
            mods("Legends").map { it.displayName }.toSet(),
        )
        assertEquals("Smart Loot", BBModManager.prettifyModName("mod_smart_loot-1.2.3.zip"))
        assertEquals("Smart Loot", BBModManager.prettifyModName("mod_smart_loot_v2.zip"))
        assertEquals("Smart Loot", BBModManager.prettifyModName("mod_smart_loot.zip"))
        assertEquals("End EIMO", BBModManager.prettifyModName("end-EIMO-239-14-2-1700000000.zip"))
    }

    @Test
    fun ofTwoVersionsAPresetTakesTheNewer() {
        legends()
        zip("mod_modern_hooks-0.9.0.zip", "mod_modern_hooks.nut")
        zip("mod_modern_hooks-0.10.0.zip", "mod_modern_hooks.nut")
        val hooks = on("Legends").filter { "hooks" in it }
        assertEquals(listOf("mod_modern_hooks-0.10.0.zip"), hooks)
        assertEquals(0, ModPacks.check("Legends", mods("Legends"), allDlcs()).single().problems)
    }

    @Test
    fun missingPartsAreNamed() {
        legends()
        assertEquals(0, ModPacks.check("Legends", mods("Legends"), allDlcs()).single().problems)
        val reforged = ModPacks.check("Reforged", mods("Reforged"), allDlcs()).single()
        assertEquals(9, reforged.parts.count { it.state == PartState.MISSING })
        val noDesert = allDlcs().map { if (it.archiveName == "data_008.dat") it.copy(installed = false) else it }
        assertEquals(listOf("8"), ModPacks.check("Legends", mods("Legends"), noDesert).single().parts
            .filter { it.state == PartState.MISSING }.map { it.name })
        assertEquals(emptyList<PackCheck>(), ModPacks.check("Vanilla", mods("Vanilla"), allDlcs()))
    }

    @Test
    fun aRequiredModThatIsOffShowsInCustom() {
        legends()
        BBModManager.saveHiddenMods(files, BBModManager.CUSTOM, setOf("mod_modern_hooks.zip"))
        val check = ModPacks.check("Custom", mods("Custom"), allDlcs()).single()
        assertEquals(listOf("Modern Hooks"), check.parts.filter { it.state == PartState.OFF }.map { it.name })
    }

    @Test
    fun aChangeInAPresetGoesIntoCustom() {
        legends()
        zip("mod_other.zip", "other.nut")
        val before = on("Legends")
        val hidden = BBModManager.hiddenAfterToggle(mods("Legends"), "mod_other.zip", true)
        assertFalse(BBModManager.wouldReplaceCustom(files, mods("Legends"), hidden))
        BBModManager.saveHiddenMods(files, BBModManager.CUSTOM, hidden)
        assertEquals(before + "mod_other.zip", on("Custom"))
        assertEquals(before, on("Legends"))
        // Another change from Legends would lose the first.
        val next = BBModManager.hiddenAfterToggle(mods("Legends"), "mod_legends-assets.zip", false)
        assertTrue(BBModManager.wouldReplaceCustom(files, mods("Legends"), next))
        assertFalse(BBModManager.wouldReplaceCustom(files, mods("Legends"), hidden))
    }

    @Test
    fun customStartsAsACopy() {
        legends()
        zip("mod_reforged_core.zip", "mod_reforged.nut")
        BBModManager.startCustom(files, mods("Legends"))
        assertEquals(on("Legends"), on("Custom"))
        // A copy can be replaced without asking, and it is made only once.
        val hidden = BBModManager.hiddenAfterToggle(mods("Legends"), "mod_modern_hooks.zip", false)
        assertFalse(BBModManager.wouldReplaceCustom(files, mods("Legends"), hidden))
        BBModManager.startCustom(files, mods("Reforged"))
        assertEquals(on("Legends"), on("Custom"))
    }

    @Test
    fun oldChangesToAPresetMoveToCustom() {
        legends()
        assertEquals("Legends", BBModManager.moveOldChanges(install, files, "Legends"))
        zip("mod_other.zip", "other.nut")
        BBModManager.saveHiddenMods(files, "Legends", setOf("mod_modern_hooks.zip"))
        assertEquals("Custom", BBModManager.moveOldChanges(install, files, "Legends"))
        assertEquals(4, on("Custom").size)
        assertEquals("Legends", BBModManager.moveOldChanges(install, files, "Legends"))
    }
}
