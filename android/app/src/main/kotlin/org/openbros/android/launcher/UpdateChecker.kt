package org.openbros.android.launcher

import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.HttpURLConnection
import java.net.URI
import java.net.URL

data class AvailableUpdate(
    val tagName: String,
    val versionLabel: String,
    val releaseUrl: String,
    val notes: String
)

/**
 * Asks GitHub for the latest release of OpenBros. It only tells the player: nothing is downloaded or installed.
 * GitHub's answer is kept in a file whose date is that of the check, so a known update also shows offline.
 */
object UpdateChecker {
    const val LATEST_RELEASE_API_URL =
        "https://api.github.com/repos/dariusaTUFFjr/openbros/releases/latest"
    const val ALLOWED_RELEASE_URL_PREFIX =
        "https://github.com/dariusaTUFFjr/openbros/releases/"
    private const val CHECK_EVERY_MS = 12 * 60 * 60 * 1000L
    private const val CONNECT_TIMEOUT_MS = 5000
    private const val READ_TIMEOUT_MS = 5000
    private const val MAX_RESPONSE_BYTES = 256 * 1024
    private const val MAX_NOTES_CHARS = 600

    /** [step]: the number after the word, as in `beta2`. */
    private data class ParsedVersion(val parts: List<Int>, val isPreRelease: Boolean, val word: String, val step: Int)

    private fun parseVersion(raw: String): ParsedVersion? {
        val trimmed = raw.trim()
        if (trimmed.isEmpty()) return null
        val noPrefix = if (trimmed.startsWith("v", ignoreCase = true)) trimmed.substring(1) else trimmed
        val noBuild = noPrefix.substringBefore('+')
        val dashIdx = noBuild.indexOf('-')
        val core = if (dashIdx >= 0) noBuild.substring(0, dashIdx) else noBuild
        val isPre = dashIdx >= 0 && dashIdx + 1 < noBuild.length
        if (core.isEmpty()) return null
        val nums = ArrayList<Int>()
        for (seg in core.split('.')) {
            if (seg.isEmpty() || !seg.all { it in '0'..'9' }) return null
            nums.add(seg.toIntOrNull() ?: return null)
        }
        val suffix = if (isPre) noBuild.substring(dashIdx + 1).lowercase() else ""
        val step = suffix.takeLastWhile { it in '0'..'9' }
        return ParsedVersion(nums, isPre, suffix.dropLast(step.length).trimEnd('.', '-'), step.toIntOrNull() ?: 0)
    }

    fun isNewerVersion(remoteTag: String, currentVersion: String): Boolean {
        val remote = parseVersion(remoteTag) ?: return false
        val current = parseVersion(currentVersion) ?: return false
        val maxLen = maxOf(remote.parts.size, current.parts.size)
        for (i in 0 until maxLen) {
            val r = remote.parts.getOrElse(i) { 0 }
            val c = current.parts.getOrElse(i) { 0 }
            if (r != c) return r > c
        }
        if (remote.isPreRelease && current.isPreRelease && remote.word == current.word) return remote.step > current.step
        return !remote.isPreRelease && current.isPreRelease
    }

    internal fun isAllowedReleaseUrl(url: String): Boolean {
        if (url.isEmpty() || url.any { it.isWhitespace() || it.code < 0x20 || it == '%' }) return false
        val normalized = runCatching { URI(url).normalize().toString() }.getOrNull() ?: return false
        return normalized.startsWith(ALLOWED_RELEASE_URL_PREFIX)
    }

    fun parseLatestRelease(jsonText: String, currentVersion: String): AvailableUpdate? {
        val obj = runCatching { JSONObject(jsonText) }.getOrNull() ?: return null
        if (obj.optBoolean("draft", false) || obj.optBoolean("prerelease", false)) return null
        val tagName = obj.optString("tag_name", "").trim()
        if (tagName.isEmpty() || !isNewerVersion(tagName, currentVersion)) return null
        val htmlUrl = obj.optString("html_url", "").trim()
        val releaseUrl = when {
            htmlUrl.isEmpty() -> "${ALLOWED_RELEASE_URL_PREFIX}latest"
            isAllowedReleaseUrl(htmlUrl) -> htmlUrl
            else -> return null
        }
        val versionLabel = if (tagName.startsWith("v", ignoreCase = true)) tagName else "v$tagName"
        val body = if (obj.isNull("body")) "" else plainText(obj.optString("body", ""))
        val notes = if (body.length <= MAX_NOTES_CHARS) body else body.take(MAX_NOTES_CHARS).trimEnd() + "..."
        return AvailableUpdate(tagName, versionLabel, releaseUrl, notes)
    }

    /** Release notes are Markdown; the launcher shows plain text. */
    internal fun plainText(markdown: String): String = markdown.replace("\r\n", "\n")
        .replace(Regex("!\\[[^\\]]*\\]\\([^)]*\\)"), "")
        .replace(Regex("\\[([^\\]]*)\\]\\([^)]*\\)"), "$1")
        .replace(Regex("(?m)^ {0,3}(#{1,6}|>)[ \\t]*(\\[!\\w+\\])?"), "")
        .replace(Regex("(?m)^([ \\t]*)[*-] "), "$1\u2022 ")
        .replace("**", "").replace("`", "")
        .replace(Regex("\n{3,}"), "\n\n")
        .trim()

    /** The newer version that GitHub told of last time, if there is one. */
    fun known(answer: File, currentVersion: String): AvailableUpdate? =
        runCatching { answer.readText() }.getOrNull()?.let { parseLatestRelease(it, currentVersion) }

    fun isDue(answer: File, nowMs: Long): Boolean = nowMs - answer.lastModified() !in 0 until CHECK_EVERY_MS

    /** Not on the main thread. False if GitHub could not be asked; what was known before then stays. */
    fun refresh(answer: File, currentVersion: String, fetch: (String) -> String? = ::fetchLatestRelease): Boolean {
        val text = fetch(currentVersion) ?: return false
        if (runCatching { JSONObject(text).getString("tag_name") }.getOrNull().isNullOrBlank()) return false
        val part = File(answer.path + ".part")
        return runCatching {
            part.writeText(text)
            part.renameTo(answer)
        }.getOrDefault(false)
    }

    private fun fetchLatestRelease(currentVersion: String): String? {
        var conn: HttpURLConnection? = null
        return try {
            conn = (URL(LATEST_RELEASE_API_URL).openConnection() as? HttpURLConnection) ?: return null
            conn.requestMethod = "GET"
            conn.connectTimeout = CONNECT_TIMEOUT_MS
            conn.readTimeout = READ_TIMEOUT_MS
            conn.instanceFollowRedirects = true
            conn.setRequestProperty("Accept", "application/vnd.github+json")
            conn.setRequestProperty("User-Agent", "OpenBros-Android/$currentVersion")
            if (conn.responseCode != HttpURLConnection.HTTP_OK) return null
            val out = ByteArrayOutputStream()
            conn.inputStream.use { input ->
                val buf = ByteArray(8192)
                var total = 0
                while (true) {
                    val n = input.read(buf)
                    if (n <= 0) break
                    total += n
                    if (total > MAX_RESPONSE_BYTES) return null
                    out.write(buf, 0, n)
                }
            }
            out.toString(Charsets.UTF_8.name())
        } catch (_: Exception) {
            null
        } finally {
            conn?.disconnect()
        }
    }
}
