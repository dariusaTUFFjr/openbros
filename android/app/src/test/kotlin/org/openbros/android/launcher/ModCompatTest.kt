package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class ModCompatTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val pre = "scripts/!mods_preload"
    private val dlcs = (1..10).map { BBDlcStatus("data_%03d.dat".format(it), "Expansion $it", true, 1) }

    private fun zip(name: String, vararg files: Pair<String, String>) {
        val data = File(folder.root, "data").apply { mkdirs() }
        ZipOutputStream(File(data, name).outputStream()).use { z ->
            for ((path, text) in files) { z.putNextEntry(ZipEntry(path)); z.write(text.toByteArray()); z.closeEntry() }
        }
    }

    private fun small(id: String, version: String, more: String = "") =
        "local mod = ::Hooks.register(\"$id\", \"$version\", \"Name\");\n$more"

    private fun hooks() = zip(
        "mod_modern_hooks.zip",
        "scripts/config/modern_hooks.nut" to "::Hooks <- {\n ID = \"mod_modern_hooks\",\n Version = \"0.7.0\",\n Name = \"Modern Hooks\",\n Mods = {}\n}",
        "$pre/mod_modern_hooks.nut" to "::Hooks.register(\"vanilla\", version, \"Vanilla\");\n::Hooks.__Mod <- ::Hooks.register(::Hooks.ID, ::Hooks.Version, ::Hooks.Name);",
    )

    private fun reforged() = zip(
        "mod_reforged_core-0.9.3.zip",
        "$pre/mod_reforged.nut" to """
            ::Reforged <- {
                Version = "0.9.3", // the version
                ID = "mod_reforged",
                Sub = { ID = "wrong" },
            };
            local requiredMods = [
                "vanilla >= 1.5.2-2",
                "mod_msu >= 1.9.0",
                "mod_modern_hooks >= 0.4.10"
                "dlc_desert",
            ];
            ::Reforged.HooksMod <- ::Hooks.register(::Reforged.ID, ::Reforged.Version, "Reforged");
            ::Reforged.HooksMod.require(requiredMods);
            ::include("mod_reforged/mod_conflicts");
        """,
        "mod_reforged/mod_conflicts.nut" to """
            ::Reforged.HooksMod.conflictWith([
                "mod_legends",
                // See https://example.org
                "mod_fencing [Is already included]"
            ]);
            local conflicts = { "mod_numbers": "Numbers gives enemies wrong names. Use https://example.org instead." };
            foreach (f in ::IO.enumerateFiles("data/")) {}
        """,
    )

    private fun msu(version: String, file: String = "mod_msu-$version.zip") = zip(
        file,
        "scripts/config/!msu.nut" to "::MSU <- { Version = \"$version\", ID = \"mod_msu\" }",
        "$pre/msu.nut" to "::MSU.MH <- ::Hooks.register(::MSU.ID, ::MSU.Version, ::MSU.Name);\n::MSU.MH.require(\"vanilla\" + \" >= 1.5.0-13\");\n::MSU.MH.conflictWith(\"mod_legends < 16.0.0\");",
    )

    private fun legends() = zip(
        "mod_legends.zip",
        "$pre/redirect.nut" to "::mods_registerMod(\"mod_hooks\", 21.1, \"modding script hooks\");",
        "$pre/register_legends.nut" to """
            ::Legends <- { ID = "mod_legends", Version = "20.0.10", Name = "Legends Mod" };
            ::mods_registerMod(::Legends.ID, ::Legends.Version, ::Legends.Name);
            ::mods_queue(::Legends.ID, [
                "mod_msu(>=1.9.0)",
                "dlc_desert",
                ">deserts_plus(>=0.12)",
                "!mod_tooltips(<=1.01)"
            ].reduce(@(p, n) ::format("%s, %s", p, n)), function () { ::x("mod_never"); });
            ::include("mod_legends/compat_defs.nut");
        """,
        "mod_legends/compat_defs.nut" to """
            ::Legends.Compat.Integrated <- [ "mod_buyback", ];
            ::Legends.Compat.HardIncompat.add("mod_avatar", "1.0.2");
            ::Legends.Compat.HardIncompat.add("mod_18bros", null, "Legends has more anyway.");
            //::Legends.Compat.HardIncompat.add("mod_fine", "2.4.1");
            ::Legends.Compat.SoftIncompat.add("mod_facts", "0.5.0"); // odd
            ::Legends.Compat.IncompatNotRegistered.add("Old Thing", [
                "scripts/old/a.nut", "scripts/old/b.nut" ], "Use another.");
        """,
    )

    private fun compat(vararg off: String): ModCompat {
        val files = File(folder.root, "files")
        BBModManager.saveHiddenMods(files, BBModManager.CUSTOM, off.toSet())
        return ModCompat.of(folder.root, BBModManager.scanMods(folder.root, files, BBModManager.CUSTOM), dlcs)
    }

    @Test
    fun versionsCompareAsInTheGame() {
        assertTrue(compareModVersions("1.10.0", "1.9.0") > 0)
        assertTrue(compareModVersions("1.5.2-3", "1.5.2-10") < 0)
        assertTrue(compareModVersions("1.5.2", "1.5.2-10") > 0)
        assertTrue(compareModVersions("99.0.1", "21.1") < 0)
        assertEquals(0, compareModVersions("1.01", "1.01"))
        assertTrue(ModRule("x", ">=", "1.9.0").matches("1.9.0"))
        assertFalse(ModRule("x", "<", "16.0.0").matches("20.0.10"))
    }

    @Test
    fun goodSetsHaveNoIssues() {
        hooks(); msu("1.9.0"); legends()
        assertEquals(emptyList<String>(), compat().issues().map { it.text })
        reforged()
        assertEquals(emptyList<String>(), compat("mod_legends.zip").issues().map { it.text })
        assertEquals(1, compat().issues().count { it.breaks })
    }

    @Test
    fun smallModsThatBreakABigOneAreNamed() {
        hooks(); msu("1.9.0"); reforged()
        zip("mod_fencing.zip", "$pre/f.nut" to small("mod_fencing", "1.0.0"))
        zip("mod_numbers_v2.zip", "scripts/config/strings.nut" to "")
        zip("mod_good.zip", "$pre/g.nut" to small("mod_good", "1.0.0"))
        val c = compat()
        assertEquals(2, c.issues().size)
        assertTrue(c.issues().any { it.text.endsWith("Is already included") })
    }

    @Test
    fun whatIsNeededIsMissingOrOff() {
        hooks(); msu("1.9.0"); reforged()
        val off = compat("mod_msu-1.9.0.zip").issues().single()
        assertEquals("mod_msu", off.missing)
        assertTrue(off.text.endsWith("which is switched off."))
        File(folder.root, "data/mod_msu-1.9.0.zip").delete()
        assertTrue(compat().issues().single().text.endsWith("which is missing."))
    }

    @Test
    fun oldAndDoubleVersionsAreNamed() {
        hooks(); msu("1.2.0"); reforged()
        assertTrue(compat().issues().single().text.endsWith("You have 1.2.0."))
        msu("1.9.0")
        assertTrue("is there 2 times" in compat().issues().single().text)
        assertEquals(0, compat("mod_msu-1.2.0.zip").issues().size)
    }

    @Test
    fun twoSmallModsThatClashAreNamedOnce() {
        hooks()
        zip("mod_a.zip", "$pre/a.nut" to small("mod_a", "1.0.0", "mod.conflictWith(\"mod_b\");"))
        zip("mod_b.zip", "$pre/b.nut" to small("mod_b", "1.0.0"))
        assertEquals(1, compat().issues().size)
    }

    @Test
    fun theListOfLegendsIsRead() {
        hooks(); msu("1.9.0"); legends()
        zip("mod_avatar.zip", "$pre/a.nut" to small("mod_avatar", "1.0.3")) // newer than the broken one
        zip("mod_18bros.zip", "$pre/b.nut" to small("mod_18bros", "1.0.0"))
        zip("mod_facts.zip", "$pre/c.nut" to small("mod_facts", "0.5.0"))
        zip("mod_buyback.zip", "$pre/d.nut" to small("mod_buyback", "0.5.0"))
        zip("mod_fine.zip", "$pre/e.nut" to small("mod_fine", "2.4.1"))
        zip("deserts.zip", "$pre/g.nut" to small("deserts_plus", "0.0.1"))
        zip("old.zip", "scripts/old/a.cnut" to "", "scripts/old/b.cnut" to "")
        val c = compat()
        assertEquals(4, c.issues().count { it.breaks }) // 18bros, buyback, deserts and the old thing
        assertTrue(c.issues().none { "Fine" in it.text })
        assertEquals(2, c.issues().count { !it.breaks })
        assertNotNull(c.issues().firstOrNull { "Use another." in it.text })
    }

    @Test
    fun whatCannotBeReadMakesItUnsure() {
        hooks(); reforged()
        assertTrue(compat().issues().single().breaks)
        zip("secret.zip", "$pre/s.cnut" to "\u0001")
        val issue = compat().issues().single()
        assertFalse(issue.breaks)
        assertEquals("mod_msu", issue.missing)
    }

    @Test
    fun localNamesBelongToTheirFile() {
        val rules = ModRulesReader.parse(listOf(
            "local ID = \"mod_a\"; ::Hooks.register(ID, \"1.0.0\", \"A\");",
            "local ID = \"mod_b\"; ::Hooks.register(ID, \"2.0.0\", \"B\"); ::mods_queue(ID, \"mod_c( == 1.2b ), !mod_d\", null);",
        ))
        assertEquals(mapOf("mod_a" to "1.0.0", "mod_b" to "2.0.0"), rules.ids)
        assertTrue(rules.needs.any { it.id == "mod_c" && it.version == "1.2b" })
        assertEquals(listOf("mod_d"), rules.conflicts.map { it.id })
        assertEquals(0, compareModVersions("1.2b", "1.2"))
    }

    @Test
    fun aPatchedModOrTheRightVersionIsFine() {
        hooks(); msu("1.9.0"); legends()
        zip("list.zip", "$pre/list.nut" to small("mod_list", "1.0.0", """
            ::Legends.Compat.IncompatButPatched.add("mod_p", "on their page", "mod_p_patch");
            ::Legends.Compat.OtherVersionCompat.add("mod_v", ["1.2", "1.3.0"]);
        """))
        zip("p.zip", "$pre/p.nut" to small("mod_p", "1.0.0"))
        zip("v.zip", "$pre/v.nut" to small("mod_v", "1.4.0"))
        assertEquals(listOf(false, true), compat().issues().map { it.breaks })
        zip("p2.zip", "$pre/p2.nut" to small("mod_p_patch", "1.0.0"))
        zip("v.zip", "$pre/v.nut" to small("mod_v", "1.2.0", "// changed"))
        assertEquals(emptyList<String>(), compat().issues().map { it.text })
    }

    @Test
    fun aHugeOddScriptIsReadQuickly() {
        val start = System.nanoTime()
        ModRulesReader.parse(listOf("a".repeat(200_000), "\"" + "\\\"".repeat(100_000), " ".repeat(200_000) + "=", "a = ".repeat(50_000)))
        assertTrue((System.nanoTime() - start) / 1_000_000_000 < 5)
    }

    @Test
    fun compiledOrStrangeModsClaimNothing() {
        zip("a.zip", "$pre/a.cnut" to "\u0001\u0002")
        zip("b.zip", "$pre/b.nut" to "::Hooks.register(getId(), \"1.0.0\", \"x\"); \" ( [ {")
        File(folder.root, "data/c.zip").writeText("not a zip")
        assertEquals(0, compat().issues().size)
    }
}
