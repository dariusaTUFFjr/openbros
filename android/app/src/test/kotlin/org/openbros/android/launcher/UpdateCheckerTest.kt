package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class UpdateCheckerTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val page = UpdateChecker.ALLOWED_RELEASE_URL_PREFIX
    private fun release(tag: String, url: String = "${page}tag/$tag") =
        """{"tag_name": "$tag", "html_url": "$url", "body": "Fixes **Ironman**.\r\n\r\n- See [the page](https://x.y)"}"""

    @Test
    fun `only a higher version is newer`() {
        assertTrue(UpdateChecker.isNewerVersion("v0.21-beta", "0.20-beta"))
        assertTrue(UpdateChecker.isNewerVersion("v0.20.1-beta", "0.20-beta"))
        assertTrue(UpdateChecker.isNewerVersion("v0.20", "0.20-beta"))
        assertTrue(UpdateChecker.isNewerVersion("v1.0", "0.20-beta"))
        assertTrue(UpdateChecker.isNewerVersion("v0.30-beta10", "0.30-beta9"))
        assertFalse(UpdateChecker.isNewerVersion("v0.30-beta1", "0.30-beta2"))
        for (tag in listOf("v0.20-beta", "v0.10-beta", "v0.9", "latest", "")) {
            assertFalse(tag, UpdateChecker.isNewerVersion(tag, "0.20-beta"))
        }
    }

    @Test
    fun `the notice has plain notes and leads to the project's own page only`() {
        val found = UpdateChecker.parseLatestRelease(release("v0.30-beta"), "0.20-beta")!!
        assertEquals("v0.30-beta", found.versionLabel)
        assertEquals("${page}tag/v0.30-beta", found.releaseUrl)
        assertEquals("Fixes Ironman.\n\n\u2022 See the page", found.notes)
        assertNull(UpdateChecker.parseLatestRelease(release("v0.30", "https://example.com/a.apk"), "0.20"))
        assertNull(UpdateChecker.parseLatestRelease(release("v0.30", "${page}../../../other/x"), "0.20"))
    }

    @Test
    fun `markdown marks are taken out of the notes`() {
        assertEquals("New\nYou need the game.", UpdateChecker.plainText("## New\n> **You need** the `game`."))
        assertEquals("Read this", UpdateChecker.plainText("> [!IMPORTANT]\n> Read this\n![a](b.jpg)"))
    }

    @Test
    fun `a failed check keeps what was known`() {
        val file = File(folder.root, "latest.json")
        assertTrue(UpdateChecker.isDue(file, System.currentTimeMillis()))
        assertNull(UpdateChecker.known(file, "0.20-beta"))

        assertTrue(UpdateChecker.refresh(file, "0.20-beta") { release("v0.30-beta") })
        assertFalse(UpdateChecker.refresh(file, "0.20-beta") { null })
        assertFalse(UpdateChecker.refresh(file, "0.20-beta") { """{"message": "rate limit"}""" })
        assertFalse(UpdateChecker.refresh(file, "0.20-beta") { "<html>log in to this Wi-Fi</html>" })
        assertEquals("v0.30-beta", UpdateChecker.known(file, "0.20-beta")?.tagName)
        assertNull(UpdateChecker.known(file, "0.30-beta")) // installed meanwhile
    }

    @Test
    fun `it asks at most twice a day, also if the clock was set back`() {
        val file = File(folder.root, "latest.json").apply { writeText("{}") }
        val at = file.lastModified()
        assertFalse(UpdateChecker.isDue(file, at + 11 * 3_600_000L))
        assertTrue(UpdateChecker.isDue(file, at + 13 * 3_600_000L))
        assertTrue(UpdateChecker.isDue(file, at - 1000L))
    }
}
