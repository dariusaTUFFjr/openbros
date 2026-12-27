package org.openbros.android.launcher

import java.io.File
import java.util.concurrent.TimeUnit

/**
 * Prepares the game on the phone: runs the same translator that the PC uses. It is a program of its own, because
 * it needs a lot of memory for a while and Android must be able to end it without ending the launcher.
 */
object PhoneTranslator {
    private const val PROGRAM = "libobs_translate.so"
    private const val MB = 1024L * 1024L

    /** What one part needs at its largest, with some room. */
    private const val JOB_BYTES = 900L * MB
    private const val NEEDED_SPACE = 300L * MB
    private const val KILLED = 137
    private val IMAGES = listOf("bb", "msvcp140", "vcruntime140")
    private val MODULE = Regex("""batch_(bb|msvcp140|vcruntime140)_O\d+_\d+\.so""")

    class Result(val ok: Boolean, val message: String)

    fun program(nativeLibraryDir: String): File = File(nativeLibraryDir, PROGRAM)

    /** Finished parts stay here until all are done, so that a stopped run can go on. */
    fun workDir(filesDir: File): File = File(filesDir, "recomp/prepare")

    /** How many parts at the same time. */
    fun jobs(cores: Int, freeBytes: Long, totalBytes: Long): Int =
        maxOf(freeBytes / JOB_BYTES, totalBytes / (4096L * MB)).coerceIn(1L, 6L).toInt().coerceAtMost(maxOf(1, cores))

    /** [onProgress]: finished parts, all parts, and the seconds that are left, or negative while unknown. */
    fun run(
        program: File,
        installDir: File,
        workDir: File,
        soDir: File,
        jobs: Int,
        isCancelled: () -> Boolean,
        onProgress: (done: Int, all: Int, secondsLeft: Int) -> Unit
    ): Result {
        workDir.mkdirs()
        val made = workDir.listFiles().orEmpty().filter { MODULE.matches(it.name) }.sumOf { it.length() }
        if (workDir.usableSpace < NEEDED_SPACE - made) return Result(false, "Not enough free space: about 300 MB are needed.")
        var parallel = jobs
        while (true) {
            val run = runOnce(program, installDir, workDir, soDir, parallel, isCancelled, onProgress)
            if (isCancelled()) return Result(false, "Stopped. The finished parts are kept for the next time.")
            if (run.exitCode == 0) return install(workDir, soDir, run.parts, run.kept)
            // 137: Android ended it, most likely for its memory. The finished parts are still there.
            if (run.exitCode != KILLED || parallel <= 1) {
                return Result(
                    false,
                    if (run.exitCode == KILLED) "Android stopped the preparation. Close other apps and try again."
                    else "The game could not be prepared: ${run.error.ifBlank { "code ${run.exitCode}" }}"
                )
            }
            parallel /= 2
        }
    }

    private class Run(val exitCode: Int, val parts: Int, val kept: Int, val error: String)

    private fun runOnce(
        program: File,
        installDir: File,
        workDir: File,
        soDir: File,
        jobs: Int,
        isCancelled: () -> Boolean,
        onProgress: (Int, Int, Int) -> Unit
    ): Run {
        val process = ProcessBuilder(
            program.path, installDir.path, "--cache", workDir.path, "--opt", "1", "--jobs", jobs.toString(),
            "--reuse", soDir.path // parts that this version would make the same are taken from there
        ).redirectErrorStream(true).start()
        // The translator's own processes end with it.
        val watcher = Thread {
            while (!runCatching { process.waitFor(300, TimeUnit.MILLISECONDS) }.getOrDefault(true)) {
                if (isCancelled()) process.destroyForcibly()
            }
        }.apply { start() }
        val finished = HashSet<String>()
        var all = 0
        var error = ""
        var startedWith = 0
        var kept = 0
        var startedAt = 0L
        try {
            process.inputStream.bufferedReader().useLines { lines ->
                for (line in lines) {
                    if (line.startsWith("[parts] ")) {
                        all = line.removePrefix("[parts] ").trim().toIntOrNull() ?: 0
                        // Those of an earlier run are listed right away.
                        startedWith = workDir.list().orEmpty().count { MODULE.matches(it) }
                        startedAt = System.nanoTime()
                        onProgress(startedWith, all, -1)
                    } else if (line.startsWith("[part] ") && finished.add(line.removePrefix("[part] ").trim())) {
                        if (finished.size <= startedWith) continue
                        val made = finished.size - startedWith
                        val seconds = (System.nanoTime() - startedAt) / 1e9
                        // Early on, several are half done and none is counted: too high a guess.
                        val left = if (made < jobs * 2) -1 else (seconds / made * (all - finished.size)).toInt()
                        onProgress(finished.size, all, left)
                    } else if (line.startsWith("[kept] ")) {
                        kept++
                    } else if (line.startsWith("ERROR: ")) {
                        error = line.removePrefix("ERROR: ")
                    }
                }
            }
        } catch (e: java.io.IOException) { // the end of a program that was stopped
            if (error.isBlank()) error = e.message.orEmpty()
        } catch (t: Throwable) { // it must not go on alone and write into the folder of the next run
            process.destroyForcibly()
            throw t
        }
        val code = process.waitFor()
        watcher.join()
        return Run(code, all, kept, error)
    }

    /** Takes the place of the old set. */
    private fun install(workDir: File, soDir: File, parts: Int, kept: Int): Result {
        val made = workDir.listFiles().orEmpty().filter { MODULE.matches(it.name) }
        val complete = made.isNotEmpty() && (parts == 0 || made.size == parts) &&
            IMAGES.all { image -> made.any { it.name.startsWith("batch_${image}_") } }
        if (!complete) {
            workDir.deleteRecursively()
            return Result(false, "Some parts are missing. Please try again.")
        }
        // Without these marks, what is left after a sudden end here is made anew.
        workDir.listFiles().orEmpty().filter { !MODULE.matches(it.name) }.forEach { it.delete() }
        if (!PreparedZipVerifier.replaceParts(soDir) { made.all { it.renameTo(File(soDir, it.name)) } }) {
            return Result(false, "The parts could not be stored.")
        }
        workDir.deleteRecursively()
        val same = if (kept > 0) ", $kept of them unchanged" else ""
        return Result(true, "The game is prepared (${made.size} parts$same).")
    }
}
