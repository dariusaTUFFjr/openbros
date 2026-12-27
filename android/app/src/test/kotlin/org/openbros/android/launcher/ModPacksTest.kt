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
    fun aVersionIsWhatTheModSays() {
        legends()
        fun hooks(name: String, version: String) = ZipOutputStream(File(install, "data/$name").outputStream()).use {
            it.putNextEntry(ZipEntry("scripts/!mods_preload/mod_modern_hooks.nut"))
            it.write("::Hooks.register(\"mod_modern_hooks\", \"$version\", \"Hooks\");".toByteArray())
            it.closeEntry()
        }
        hooks("mod_modern_hooks.zip", "0.10.0")
        hooks("hooks-1-9-9-9-1600000000.zip", "0.9.0")
        assertEquals(setOf("mod_modern_hooks.zip"), on("Legends").filterTo(HashSet()) { "hooks" in it })
        assertEquals(listOf(1L, 9L, 0L), ModPacks.versionOf("MSU-479-1-9-0-1750000000.zip"))
        assertEquals("Smart Loot", BBModManager.prettifyModName("mod_smart_loot-1.2.ZIP"))
        assertEquals("Smart Loot", BBModManager.prettifyModName("mod_smart_loot-1.2 (1).zip"))
    }

    @Test
    fun aSaveBelongsToTheProfileWithJustItsMods() {
        assertEquals("Vanilla", ModPacks.profileOf(setOf("vanilla", "dlc_desert")))
        assertEquals("Legends", ModPacks.profileOf(setOf("mod_legends", "mod_msu", "vanilla")))
        // As a save of Legends 20.0.10 lists them.
        val legends = setOf("vanilla", "dlc_desert", "mod_legends", "mod_legends_assets", "mod_legends_compat_check", "mod_legends_load_order_fix", "mod_hooks", "mod_modern_hooks", "mod_msu")
        assertEquals("Legends", ModPacks.profileOf(legends))
        assertEquals("Custom", ModPacks.profileOf(legends + "mod_legends_extra"))
        assertEquals(listOf("mod_legends_extra"), ModPacks.notIn(ModPacks.packOf(legends)!!, legends + "mod_legends_extra"))
    }

    private fun written(name: String, file: String, text: String) = ZipOutputStream(File(install, "data/$name").outputStream()).use {
        it.putNextEntry(ZipEntry("scripts/!mods_preload/$file"))
        it.write(text.toByteArray())
        it.closeEntry()
    }

    /** Legends as it may look one day: its script has another name, and it asks for one mod more. */
    private fun nextLegends() = written(
        "mod_legends-21.zip", "legends_start.nut",
        "::mods_registerMod(\"mod_legends\", \"21.0.0\", \"Legends\");\n" +
            "::mods_queue(\"mod_legends\", \"mod_msu(>=1.9.0), mod_legends_assets, mod_legends_sounds(>=2.0.0), dlc_desert\", function() {});",
    )

    @Test
    fun aRenamedScriptIsNoOtherMod() {
        legends()
        File(install, "data/mod_legends-20.0.10.zip").delete()
        nextLegends()
        assertTrue("mod_legends-21.zip" in on("Legends"))
        assertEquals("Legends", mods("Legends").first { it.fileName == "mod_legends-21.zip" }.displayName)
    }

    @Test
    fun whatABigModAsksForIsOnToo() {
        legends()
        File(install, "data/mod_legends-20.0.10.zip").delete()
        nextLegends()
        fun missing() = ModPacks.check("Legends", mods("Legends"), allDlcs()).single().parts.filter { it.state != PartState.ON }.map { it.name }
        assertEquals(listOf("mod_legends_sounds"), missing())
        fun sounds(version: String) =
            written("sounds_$version.zip", "sounds.nut", "::Hooks.register(\"mod_legends_sounds\", \"$version\", \"Sounds\").require(\"mod_more\");")
        sounds("1.0.0")
        sounds("2.1.0")
        written("more.zip", "more.nut", "::Hooks.register(\"mod_more\", \"1.0.0\", \"More\");")
        written("other.zip", "other.nut", "::Hooks.register(\"mod_other\", \"1.0.0\", \"Other\");")
        assertEquals(
            setOf("mod_legends-21.zip", "mod_legends-assets.zip", "MSU-479-1-9-0-1750000000.zip", "mod_modern_hooks.zip", "sounds_2.1.0.zip", "more.zip"),
            on("Legends"),
        )
        assertEquals(emptyList<String>(), missing())
        assertEquals("Legends", ModPacks.profileOf(setOf("vanilla", "mod_legends", "mod_msu", "mod_legends_sounds", "mod_more")))
        assertEquals("Custom", ModPacks.profileOf(setOf("vanilla", "mod_legends", "mod_other")))
    }

    @Test
    fun aModThatBringsAnotherAlongDoesNotStandInForIt() {
        legends()
        written("mod_pack-9.zip", "pack.nut", "::Hooks.register(\"mod_msu\", \"9.0.0\", \"MSU\");\n::Hooks.register(\"mod_pack\", \"9.0.0\", \"Pack\");")
        assertFalse("mod_pack-9.zip" in on("Legends"))
        assertEquals("Pack", mods("Legends").first { it.fileName == "mod_pack-9.zip" }.displayName)
    }

    @Test
    fun whatTheZipsSayIsKept() {
        legends()
        nextLegends()
        val zips = File(install, "data").listFiles()!!.toList()
        val store = File(folder.root, "index.json")
        val first = ModIndex.of(zips, store)
        assertTrue("mod_legends-21.zip" in store.readText())
        val again = ModIndex.read(store)!!
        assertEquals(first.values.map { it.ids }.toSet(), again.values.map { it.ids }.toSet())
        assertEquals(first.values.map { it.versions }.toSet(), again.values.map { it.versions }.toSet())
        assertEquals(
            first.values.flatMap { f -> f.needs.map { it.id + it.op + it.version } }.toSet(),
            again.values.flatMap { f -> f.needs.map { it.id + it.op + it.version } }.toSet(),
        )
        store.writeText("{")
        assertEquals(null, ModIndex.read(store))
    }

    @Test
    fun whatIsOffStaysOffAfterAnUpdate() {
        BBModManager.saveHiddenMods(files, BBModManager.CUSTOM, setOf("mod_a-1.0.zip"))
        BBModManager.keepOff(files, setOf("mod_a-1.0.zip", "mod_b-1.0.zip"), setOf("mod_a-1.1.zip", "mod_b-1.1.zip"))
        assertEquals(setOf("mod_a-1.0.zip", "mod_a-1.1.zip"), BBModManager.loadHiddenMods(files, BBModManager.CUSTOM))
    }

    @Test
    fun anOldVersionThatIsOffDoesNotSwitchTheNextOneOff() {
        BBModManager.saveHiddenMods(files, BBModManager.CUSTOM, setOf("mod_a-1.0.zip"))
        BBModManager.keepOff(files, setOf("mod_a-1.0.zip", "mod_a-1.1.zip"), setOf("mod_a-1.2.zip"))
        assertFalse("mod_a-1.2.zip" in BBModManager.loadHiddenMods(files, BBModManager.CUSTOM))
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
    fun aProfileThatHadEveryModOnIsKeptOnce() {
        legends()
        zip("mod_other.zip", "other.nut")
        assertEquals("Custom", BBModManager.moveOldChanges(install, files, "Legends"))
        assertEquals(5, on("Custom").size)
        assertEquals("Legends", BBModManager.moveOldChanges(install, files, "Legends"))
    }

    @Test
    fun bothBigModsAreNeverPutTogether() {
        legends()
        zip("mod_reforged_core.zip", "mod_reforged.nut")
        assertEquals("Legends", BBModManager.moveOldChanges(install, files, "Legends"))
        assertFalse(BBModManager.hiddenModsFile(files, BBModManager.CUSTOM).isFile)
    }

    @Test
    fun aNewInstallKeepsItsProfile() {
        assertEquals("Legends", BBModManager.moveOldChanges(install, files, "Legends")) // before the import
        legends()
        zip("mod_other.zip", "other.nut")
        assertEquals("Legends", BBModManager.moveOldChanges(install, files, "Legends"))
    }

    @Test
    fun theOtherPresetIsLookedAtToo() {
        legends()
        BBModManager.saveHiddenMods(files, "Legends", setOf("mod_modern_hooks.zip"))
        assertEquals("Vanilla", BBModManager.moveOldChanges(install, files, "Vanilla"))
        assertEquals(3, on("Custom").size)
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
