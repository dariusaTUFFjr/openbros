package org.openbros.android.launcher

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File

/**
 * Mirrors Battle Brothers' `log.html`, `bb_report.txt` (with `/proc/self/smaps` OOM breakdown),
 * and `obs_pgo.txt` back into the user's SAF game folder after a session so they are easy to
 * inspect on Android or copy to a PC (ported from OpenWSE2 `GameLog.kt`).
 */
object GameLog {
    const val LOG_HTML_NAME = "log.html"
    const val REPORT_NAME = "bb_report.txt"
    const val PGO_PROFILE_NAME = "obs_pgo.txt"

    fun copyLogHtmlToFolder(context: Context, tree: Uri): String =
        copyFileToFolder(
            context,
            tree,
            UserStorage.gameLogHtmlFile(context.filesDir),
            LOG_HTML_NAME,
            "text/html",
            "Battle Brothers wrote no $LOG_HTML_NAME"
        )

    fun copyReportToFolder(context: Context, tree: Uri): String =
        copyFileToFolder(
            context,
            tree,
            UserStorage.crashReportFile(context.filesDir),
            REPORT_NAME,
            "text/plain",
            "No $REPORT_NAME was generated"
        )

    fun copyPgoProfileToFolder(context: Context, tree: Uri): String =
        copyFileToFolder(
            context,
            tree,
            UserStorage.pgoProfileFile(context.filesDir),
            PGO_PROFILE_NAME,
            "text/plain",
            "No PGO profile was recorded"
        )

    fun copyFileToFolder(
        context: Context,
        tree: Uri,
        src: File,
        name: String,
        mimeType: String,
        missing: String
    ): String {
        if (!src.isFile) return missing
        return try {
            val bytes = src.readBytes()
            val resolver = context.contentResolver
            val root = DocumentsContract.getTreeDocumentId(tree)
            val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, root)
            val projection = arrayOf(
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME
            )
            var existing: String? = null
            resolver.query(children, projection, null, null, null)?.use { c ->
                while (existing == null && c.moveToNext()) {
                    if (c.getString(1).equals(name, ignoreCase = true)) existing = c.getString(0)
                }
            }
            val target = existing?.let { DocumentsContract.buildDocumentUriUsingTree(tree, it) }
                ?: DocumentsContract.createDocument(
                    resolver,
                    DocumentsContract.buildDocumentUriUsingTree(tree, root),
                    mimeType,
                    name
                )
                ?: return "Could not create $name in the Battle Brothers folder"
            resolver.openOutputStream(target, "wt")?.use { it.write(bytes) }
                ?: return "Could not write $name in the Battle Brothers folder"
            "Copied $name (${bytes.size} bytes) to Battle Brothers folder"
        } catch (t: Throwable) {
            "Copy of $name failed (${t.javaClass.simpleName}: ${t.message})"
        }
    }
}
