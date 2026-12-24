package org.openbros.android

import android.content.Context
import android.net.Uri
import android.os.Handler
import android.os.Looper
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.openbros.android.launcher.SaveManager

/**
 * The launcher's work with files, one job at a time because they change the same folders. It belongs to the
 * process: Android may build the launcher's screen anew while a job runs. Everything here is for the main
 * thread, apart from [stopped] and [report].
 */
internal object LauncherWork {
    var busy by mutableStateOf(false)
        private set

    /** 0..1, or negative when unknown. */
    var progress by mutableFloatStateOf(-1f)
        private set

    /** The job that runs looks at [stopped]. */
    var stoppable by mutableStateOf(false)
        private set

    /** What the last import had to say, and what the last job with saves had. */
    var importStatus by mutableStateOf("")
    var saveStatus by mutableStateOf("")

    /** Counts up whenever files may have changed. */
    var changes by mutableIntStateOf(0)
    var folderImports by mutableIntStateOf(0)

    /** A prepared zip that lay in the game folder, until the player has decided about it. */
    var foundZip by mutableStateOf<FoundZip?>(null)

    @Volatile
    var stopped = false
        private set

    private val main = Handler(Looper.getMainLooper())

    class FoundZip(val uri: Uri, val stamp: String, val modifiedMs: Long)

    /** [longTask]: shown as a notification, which also keeps Android from ending it in the background. */
    fun start(context: Context, longTask: String?, work: () -> String, done: (String) -> Unit) {
        if (busy) {
            done("Please wait until the current task is done.")
            return
        }
        busy = true
        stopped = false
        stoppable = longTask != null
        val app = context.applicationContext
        if (longTask != null) {
            PrepForegroundService.onStopRequested = { stopped = true }
            PrepForegroundService.start(app, longTask)
        }
        Thread {
            val message = runCatching(work).getOrElse { "Failed: ${it.message ?: it.javaClass.simpleName}" }
            main.post {
                if (longTask != null) {
                    PrepForegroundService.onStopRequested = null
                    PrepForegroundService.stop(app)
                }
                busy = false
                stoppable = false
                progress = -1f
                done(message)
                ++changes
            }
        }.start()
    }

    private var copying = false

    /**
     * Copies new saves to the player's folder. Not a job of [start]: it changes nothing here, and the player
     * should not wait for it. [quiet]: says something only if saves were copied or could not be.
     */
    fun copySaves(context: Context, folder: Uri, quiet: Boolean) {
        if (copying) return
        copying = true
        val app = context.applicationContext
        Thread {
            val result = runCatching { SaveManager.syncSavesToMirror(app, app.filesDir, folder) }
                .getOrElse { SaveManager.MirrorResult(0, 1, "Could not copy the saves: ${it.message ?: it.javaClass.simpleName}") }
            main.post {
                copying = false
                if (!quiet || result.copied > 0 || result.failed > 0) saveStatus = result.message
                ++changes
            }
        }.start()
    }

    /** From the job's own thread. */
    fun report(part: Float) {
        main.post { if (busy) progress = part }
    }

    fun report(part: Float, text: String) {
        main.post {
            if (busy) {
                progress = part
                importStatus = text
            }
        }
    }

    fun stop() {
        stopped = true
        stoppable = false
    }
}
