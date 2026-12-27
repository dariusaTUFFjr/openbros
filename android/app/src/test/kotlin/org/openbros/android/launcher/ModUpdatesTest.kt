package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.security.MessageDigest
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class ModUpdatesTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val answers get() = File(folder.root, "mod_versions.json")

    private fun mod(name: String, id: String, version: String, vararg pages: String, readme: String? = null): InstalledMod {
        val zip = File(folder.root, "data/$name").apply { parentFile!!.mkdirs() }
        ZipOutputStream(zip.outputStream()).use { z ->
            z.putNextEntry(ZipEntry("scripts/!mods_preload/$id.nut"))
            z.write("""::X <- { ID = "$id", Version = "$version", Url = "${pages.firstOrNull().orEmpty()}" }
                ::X.Hooks <- ::Hooks.register(::X.ID, ::X.Version, "X");""".toByteArray())
            for (p in pages) z.write("\n::X.Mod.Registry.addModSource(::MSU.System.Registry.ModSourceDomain.Any, ${if (p == pages[0]) "::X.Url" else "\"$p\""});".toByteArray())
            readme?.let { z.putNextEntry(ZipEntry("README.md")); z.write(it.toByteArray()) }
        }
        return ModUpdates.installed(folder.root, listOf(BBModEntry(name, name, zip.length(), true, false))).single()
    }

    private fun sum(mod: InstalledMod) = MessageDigest.getInstance("MD5").digest(mod.file.readBytes()).joinToString("") { "%02x".format(it) }
    private fun file(name: String, version: String, category: String, date: Int, id: Int = 7) =
        """{"modId":$id,"name":"$name","version":"$version","category":"$category","date":$date}"""

    /** Nexus Mods as it answers: which zips it knows, and the files of page 7. */
    private fun nexus(known: Map<String, String>, vararg files: String): (String) -> String? = { q ->
        if ("fileHashes" in q) """{"data":{"fileHashes":[${known.entries.joinToString(",") { """{"md5":"${it.key}","gameId":1688,"modFile":${it.value}}""" }}]}}"""
        else """{"data":{"m7":[${files.joinToString(",")}]}}"""
    }

    @Test
    fun `only real mod pages are used`() {
        assertEquals("https://github.com/A-b/mod.x", ModPage.of("https://github.com/A-b/mod.x/")!!.url)
        assertEquals("https://www.nexusmods.com/battlebrothers/mods/60", ModPage.of("https://www.nexusmods.com/battlebrothers/mods/60?tab=files")!!.url)
        for (bad in listOf("https://github.com/a/b/tree/main/c", "https://example.com/github.com/a/b", "https://nexusmods.com/skyrim/mods/1", "github", "")) {
            assertNull(bad, ModPage.of(bad))
        }
    }

    @Test
    fun `of several mods in a zip the one that it is named after counts`() {
        fun zipOf(name: String): InstalledMod {
            val zip = File(folder.root, "data/$name").apply { parentFile!!.mkdirs() }
            ZipOutputStream(zip.outputStream()).use { z ->
                z.putNextEntry(ZipEntry("scripts/!mods_preload/a.nut"))
                z.write("""::Hooks.register("mod_old", "21.1", "Old"); ::Hooks.register("mod_a", "1.0.0", "A");""".toByteArray())
            }
            return ModUpdates.installed(folder.root, listOf(BBModEntry(name, name, zip.length(), true, false))).single()
        }
        assertEquals("mod_a" to "1.0.0", zipOf("mod_a_core-2.0.zip").let { it.id to it.version })
        assertEquals("3.1", zipOf("mod_b-3.1.zip").version)
        assertEquals("21.1", zipOf("mod_b.zip").version)
    }

    @Test
    fun `a version is found in a tag`() {
        assertEquals("1.2", ModUpdates.versionIn("v1.2"))
        assertEquals("1.2.3-beta", ModUpdates.versionIn("release-1.2.3-beta"))
        assertEquals("1.3", ModUpdates.versionIn("mod2-1.3"))
        assertNull(ModUpdates.versionIn("latest"))
    }

    @Test
    fun `a mod that names nothing is found by its file`() {
        val mod = mod("whatever.zip", "mod_a", "1.0")
        val ask = nexus(mapOf(sum(mod) to file("mod_a-1.0", "1.0", "ARCHIVED", 10)), file("mod_a-1.0", "1.0", "ARCHIVED", 10), file("mod_a-1.1", "1.1", "MAIN", 20))
        assertTrue(ModUpdates.refresh(answers, listOf(mod), { null }, ask))
        val found = ModUpdates.known(answers, listOf(mod)).single()
        assertEquals(listOf("1.0", "1.1", "https://www.nexusmods.com/battlebrothers/mods/7"), listOf(found.has, found.newest, found.page.url))
    }

    @Test
    fun `another mod on the same page is not its update`() {
        val assets = mod("mod_r_assets-0.1.zip", "mod_r_assets", "0.1", "https://www.nexusmods.com/battlebrothers/mods/7")
        val files = arrayOf(file("mod_r_assets", "0.1", "ARCHIVED", 10), file("mod_r_core", "0.9", "ARCHIVED", 5), file("mod_r_core", "0.10", "MAIN", 20))
        assertTrue(ModUpdates.refresh(answers, listOf(assets), { null }, nexus(mapOf(sum(assets) to files[0]), *files)))
        assertEquals(emptyList<ModUpdate>(), ModUpdates.known(answers, listOf(assets)))
        assertTrue(ModUpdates.refresh(answers, listOf(assets), { null }, nexus(emptyMap(), *files))) // not known by its file either
        assertEquals(emptyList<ModUpdate>(), ModUpdates.known(answers, listOf(assets)))
        // One that came later under a new name took its place.
        assertTrue(ModUpdates.refresh(answers, listOf(assets), { null }, nexus(mapOf(sum(assets) to files[0]), files[0], file("mod_r", "0.2", "MAIN", 20))))
        assertEquals("0.2", ModUpdates.known(answers, listOf(assets)).single().newest)
    }

    @Test
    fun `GitHub is asked for the page in the scripts or the readme`() {
        val a = mod("mod_a.zip", "mod_a", "1.0", "https://github.com/x/a", "https://www.nexusmods.com/battlebrothers/mods/7")
        val b = mod("mod_b.zip", "mod_b", "2.0", readme = "Needs [Q](https://github.com/x/q). [Get it](https://github.com/x/b/releases)")
        assertTrue(ModUpdates.refresh(answers, listOf(a, b), { if (it.path == "x/a") "v1.1" else "2.0" }, { null }))
        assertEquals(listOf("mod_a.zip"), ModUpdates.known(answers, listOf(a, b)).map { it.fileName })
        assertEquals(0, ModUpdates.unknown(answers, listOf(a, b)))
        assertTrue(ModUpdates.refresh(answers, listOf(a, b), { "1.1" }, nexus(emptyMap(), file("mod_a", "1.2", "MAIN", 9)))) // the newer of both
        assertEquals("1.2", ModUpdates.known(answers, listOf(a, b)).single().newest)
        assertEquals(listOf("Nexus Mods"), ModUpdates.known(answers, listOf(a, b)).single().pages.map { it.site })
        assertTrue(ModUpdates.refresh(answers, listOf(a, b), { "v1.2" }, nexus(emptyMap(), file("mod_a", "1.2", "MAIN", 9)))) // on both
        assertEquals(listOf("GitHub", "Nexus Mods"), ModUpdates.known(answers, listOf(a, b)).single().pages.map { it.site })
    }

    @Test
    fun `a failed check keeps what was known, and a new mod is looked up at once`() {
        val a = mod("mod_a.zip", "mod_a", "1.0", "https://github.com/x/a")
        val now = System.currentTimeMillis()
        assertTrue(ModUpdates.isDue(answers, listOf(a), now))
        assertTrue(ModUpdates.refresh(answers, listOf(a), { "1.1" }, { null }))
        assertFalse(ModUpdates.refresh(answers, listOf(a), { null }, { "<html>log in to this Wi-Fi</html>" }))
        assertEquals("1.1", ModUpdates.known(answers, listOf(a)).single().newest)
        assertFalse(ModUpdates.isDue(answers, listOf(a), answers.lastModified()))
        val b = mod("mod_b.zip", "mod_b", "1.0")
        assertTrue(ModUpdates.isDue(answers, listOf(a, b), answers.lastModified()))
        assertFalse(ModUpdates.isDue(answers, emptyList(), now))
    }

    @Test
    fun `an older version that is still there is no news`() {
        val old = mod("mod_a-1.0.zip", "mod_a", "1.0", "https://github.com/x/a")
        val new = mod("mod_a-1.1.zip", "mod_a", "1.1", "https://github.com/x/a")
        assertTrue(ModUpdates.refresh(answers, listOf(old, new), { "1.1" }, { null }))
        assertEquals(emptyList<ModUpdate>(), ModUpdates.known(answers, listOf(old, new)))
    }
}
