package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/** With a shell script in place of the translator. */
class PhoneTranslatorTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val soDir by lazy { File(folder.root, "cache/arm64_so").apply { mkdirs() } }
    private val workDir by lazy { File(folder.root, "prepare") }
    private val names = listOf("batch_bb_O1_0.so", "batch_msvcp140_O1_0.so", "batch_vcruntime140_O1_0.so")

    // $3 is the folder for the parts, $7 the number of jobs.
    private fun program(text: String) = File(folder.root, "translate.sh").apply {
        writeText("#!/bin/sh\n$text\n")
        setExecutable(true)
    }

    private val makeAll = "echo '[parts] 3'; for n in ${names.joinToString(" ")}; do echo new > \"\$3/\$n\"; echo \"[part] \$n\"; done"

    private fun run(program: File, jobs: Int = 1, cancelled: () -> Boolean = { false }, seen: MutableList<Int> = mutableListOf()) =
        PhoneTranslator.run(program, folder.root, workDir, soDir, jobs, cancelled) { done, _, _ -> seen += done }

    @Test
    fun replacesTheOldSetWhenAllPartsAreThere() {
        File(soDir, "batch_bb_O1_9.so").writeText("old")
        val seen = mutableListOf<Int>()
        val result = run(program(makeAll), seen = seen)
        assertTrue(result.message, result.ok)
        assertEquals(names.toSet(), soDir.list()!!.toSet())
        assertEquals(3, seen.last())
        assertFalse(workDir.exists())
    }

    @Test
    fun offersTheOldPartsAndSaysHowManyWereKept() {
        File(soDir, names[0]).writeText("old")
        val reuse = "test \"\$8\" = --reuse && cp \"\$9/${names[0]}\" \"\$3/${names[0]}\" && echo '[kept] ${names[0]}'"
        val result = run(program("$makeAll; $reuse"))
        assertTrue(result.message, result.ok && result.message.contains("1 of them unchanged"))
        assertEquals("old", File(soDir, names[0]).readText())
    }

    @Test
    fun keepsTheOldSetWhenSomethingGoesWrong() {
        File(soDir, "batch_bb_O1_9.so").writeText("old")
        val refused = run(program("echo 'ERROR: not a program of the game'; exit 2"))
        assertFalse(refused.ok)
        assertTrue(refused.message, refused.message.contains("not a program of the game"))
        assertFalse(run(program("echo '[parts] 3'; echo x > \"\$3/${names[0]}\"")).ok)
        assertEquals("old", File(soDir, "batch_bb_O1_9.so").readText())
    }

    @Test
    fun triesFewerAtOnceWhenAndroidEndsIt() {
        val result = run(program("if [ \"\$7\" -gt 1 ]; then kill -9 $$; fi; $makeAll"), jobs = 4)
        assertTrue(result.message, result.ok)
    }

    @Test
    fun stopsAndKeepsTheFinishedParts() {
        val start = System.nanoTime()
        val slow = program("echo '[parts] 3'; echo x > \"\$3/${names[0]}\"; echo '[part] ${names[0]}'; exec sleep 30")
        val result = run(slow, cancelled = { File(workDir, names[0]).exists() })
        assertFalse(result.ok)
        assertTrue(File(workDir, names[0]).exists())
        assertTrue((System.nanoTime() - start) / 1e9 < 20)
    }

    @Test
    fun jobsFitTheMemory() {
        val gb = 1024L * 1024L * 1024L
        assertEquals(1, PhoneTranslator.jobs(8, gb / 2, 3 * gb))
        assertEquals(3, PhoneTranslator.jobs(8, 3 * gb, 11 * gb))
        assertEquals(6, PhoneTranslator.jobs(8, 12 * gb, 16 * gb))
        assertEquals(2, PhoneTranslator.jobs(2, 12 * gb, 16 * gb))
    }
}
