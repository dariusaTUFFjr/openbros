package org.openbros.android.launcher

import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLDecoder
import java.security.MessageDigest
import java.util.zip.ZipFile

/** A mod's page. The address is put together again from its checked parts, so a mod cannot lead anywhere else. */
data class ModPage(val onNexus: Boolean, val path: String) {
    val url: String get() = if (onNexus) "https://www.nexusmods.com/battlebrothers/mods/$path" else "https://github.com/$path"
    val site: String get() = if (onNexus) "Nexus Mods" else "GitHub"

    companion object {
        /** Not a folder in a project: its newest release can be of another mod. */
        private val GITHUB = Regex("""^https?://(?:www\.)?github\.com/([\w-]+)/([\w.-]*[\w-])/?(?:releases/?.*)?$""", RegexOption.IGNORE_CASE)
        private val NEXUS = Regex("""^https?://(?:www\.)?nexusmods\.com/battlebrothers/mods/(\d{1,8})(?:[/?#].*)?$""", RegexOption.IGNORE_CASE)

        fun of(address: String): ModPage? {
            NEXUS.find(address.trim())?.let { return ModPage(true, it.groupValues[1]) }
            return GITHUB.find(address.trim())?.let { ModPage(false, "${it.groupValues[1]}/${it.groupValues[2].removeSuffix(".git")}") }
        }
    }
}

/** [version] is null where the mod's scripts cannot be read and its file name has none. */
class InstalledMod(val file: File, val id: String, val version: String?, pages: List<ModPage>) {
    val key = "${file.name}|${file.length()}|${file.lastModified()}"
    val gitHub: ModPage? = pages.firstOrNull { !it.onNexus }
    val nexus: String? = pages.firstOrNull { it.onNexus }?.path
}

/** [pages]: every page that has the newest version. */
data class ModUpdate(val fileName: String, val has: String, val newest: String, val page: ModPage, val pages: List<ModPage> = listOf(page))

/**
 * Looks for newer versions of any mod. Nexus Mods knows a zip that was downloaded there by its fingerprint; other mods name
 * their page in their scripts or their readme. It only tells the player: nothing is downloaded. What was found is kept
 * in a file whose date is that of the check.
 */
object ModUpdates {
    private const val NEXUS_API = "https://api.nexusmods.com/v2/graphql"
    private const val GAME_ID = 1688
    private const val TIMEOUT_MS = 8000
    private const val MAX_ANSWER = 2 * 1024 * 1024
    private const val MAX_README = 64 * 1024
    private const val AT_ONCE = 20

    /** A version at the end of a tag: `v1.2`, `release-1.2.3-beta`. */
    private val VERSION = Regex("""(?<![\w.])v?(\d+(?:\.\d+)*(?:[-+][0-9A-Za-z.+-]+)?)$""", RegexOption.IGNORE_CASE)
    private val IN_FILE_NAME = Regex("""[-_ ]v?(\d+(?:\.\d+)+)(?: ?\(\d+\))?\.zip$""", RegexOption.IGNORE_CASE)
    private val RELEASES_LINK = Regex("""https://github\.com/[\w-]+/[\w.-]+/releases""", RegexOption.IGNORE_CASE)

    internal fun versionIn(tag: String): String? = VERSION.find(tag.trim().take(80))?.groupValues?.get(1)

    /** Reads the zips: not on the main thread. */
    fun installed(installDir: File, mods: List<BBModEntry>): List<InstalledMod> = mods.map { mod ->
        val zip = File(installDir, "data/${mod.fileName}")
        val rules = ModRulesReader.read(zip)
        // A zip can register several mods, such as a stand-in for an older one: its own is the one that it is named after.
        val named = rules.ids.entries.filter { nameOf(mod.fileName).startsWith(nameOf(it.key)) }.maxByOrNull { it.key.length }
        val inFileName = IN_FILE_NAME.find(mod.fileName)?.groupValues?.get(1)
        val main = named ?: rules.ids.entries.firstOrNull()?.takeIf { rules.ids.size == 1 || inFileName == null }
        val pages = rules.pages.mapNotNull(ModPage::of)
        InstalledMod(
            zip,
            main?.key ?: nameOf(mod.fileName),
            main?.value?.let(::versionIn) ?: inFileName,
            if (pages.any { !it.onNexus }) pages else pages + listOfNotNull(pageInReadme(zip))
        )
    }

    /** A readme names other mods too; a link to releases is to its own. */
    private fun pageInReadme(zip: File): ModPage? = runCatching {
        ZipFile(zip).use { z ->
            val entry = z.entries().asSequence().firstOrNull { it.name.lowercase() in setOf("readme.md", "readme.txt") } ?: return null
            val part = ByteArray(MAX_README)
            var size = 0
            z.getInputStream(entry).use { input ->
                while (size < part.size) {
                    val n = input.read(part, size, part.size - size)
                    if (n < 0) break
                    size += n
                }
            }
            RELEASES_LINK.findAll(String(part, 0, size)).map { it.value }.distinct().singleOrNull()?.let(ModPage::of)
        }
    }.getOrNull()

    private fun nameOf(fileName: String) =
        BBModManager.prettifyModName(if (fileName.endsWith(".zip", ignoreCase = true)) fileName else "$fileName.zip").lowercase()

    /** For each mod the newest version on its pages, also if that is the installed one. */
    private fun answers(file: File): Map<String, List<ModUpdate>> = runCatching {
        val all = JSONObject(file.readText())
        all.keys().asSequence().associateWith { key ->
            val list = all.getJSONArray(key)
            (0 until list.length()).map { list.getJSONObject(it) }.mapNotNull {
                ModPage.of(it.getString("page"))?.let { page -> ModUpdate(key.substringBefore('|'), it.getString("has"), it.getString("newest"), page) }
            }
        }
    }.getOrDefault(emptyMap())

    fun known(file: File, mods: List<InstalledMod>): List<ModUpdate> {
        val answers = answers(file)
        return mods.mapNotNull { mod ->
            // Of two versions of a mod in the folder, the older one is no news.
            if (mods.any { it.id == mod.id && newer(it.version, mod.version) }) return@mapNotNull null
            val found = answers[mod.key].orEmpty().filter { newer(it.newest, it.has) }
            val best = found.reduceOrNull { best, next -> if (newer(next.newest, best.newest)) next else best }
            best?.copy(pages = found.filter { !newer(best.newest, it.newest) }.map { it.page })
        }
    }

    private fun newer(a: String?, b: String?) = a != null && b != null && UpdateChecker.isNewerVersion(a, b)

    /** How many mods no page was found for. */
    fun unknown(file: File, mods: List<InstalledMod>): Int = answers(file).let { all -> mods.count { all[it.key].isNullOrEmpty() } }

    /** Also when a mod was added or changed since. */
    fun isDue(file: File, mods: List<InstalledMod>, nowMs: Long): Boolean =
        mods.isNotEmpty() && (UpdateChecker.isDue(file, nowMs) || !answers(file).keys.containsAll(mods.map { it.key }))

    /** Not on the main thread. False if neither site could be asked; what was known before then stays. */
    fun refresh(
        file: File,
        mods: List<InstalledMod>,
        gitHub: (ModPage) -> String? = ::askGitHub,
        nexus: (String) -> String? = ::askNexus
    ): Boolean {
        val before = answers(file)
        val tags = HashMap<ModPage, String>()
        for (page in mods.mapNotNull { it.gitHub }.distinct()) tags[page] = gitHub(page) ?: break // the others would only wait too
        val onNexus = findOnNexus(mods, nexus)
        if (tags.isEmpty() && onNexus == null) return false
        val now = JSONObject()
        for (mod in mods) {
            val old = before[mod.key].orEmpty()
            val tag = mod.gitHub?.let { tags[it] }
            val ofGitHub = if (mod.gitHub == null || tag == null) old.firstOrNull { !it.page.onNexus } else {
                versionIn(tag)?.let { ModUpdate(mod.file.name, mod.version ?: return@let null, it, mod.gitHub) }
            }
            val ofNexus = if (onNexus == null) old.firstOrNull { it.page.onNexus } else onNexus[mod.key]
            now.put(mod.key, JSONArray(listOfNotNull(ofGitHub, ofNexus).map {
                JSONObject().put("page", it.page.url).put("has", it.has).put("newest", it.newest)
            }))
        }
        val part = File(file.path + ".part")
        return runCatching {
            part.writeText(now.toString())
            part.renameTo(file)
        }.getOrDefault(false)
    }

    /** A file on Nexus Mods. [date] is in seconds. */
    private class NexusFile(val mod: String, val name: String, val version: String, val current: Boolean, val date: Long)

    /** Null if Nexus Mods did not answer. */
    private fun findOnNexus(mods: List<InstalledMod>, ask: (String) -> String?): Map<String, ModUpdate>? = runCatching {
        val sums = mods.associateBy({ it.key }, { md5(it.file) })
        val own = HashMap<String, NexusFile>()
        for (some in sums.values.distinct().chunked(AT_ONCE)) {
            val list = some.joinToString(",") { "\"$it\"" }
            val found = data(ask("{ fileHashes(md5s:[$list]) { md5 gameId modFile { modId name version category date } } }") ?: return null)
                .getJSONArray("fileHashes")
            for (i in 0 until found.length()) {
                val one = found.getJSONObject(i)
                val at = one.optJSONObject("modFile") ?: continue
                if (one.optInt("gameId") == GAME_ID) own[one.getString("md5")] = fileOf(at, at.getInt("modId").toString())
            }
        }
        val pageOf = mods.associateBy({ it.key }, { own[sums[it.key]]?.mod ?: it.nexus })
        val files = HashMap<String, List<NexusFile>>()
        for (some in pageOf.values.filterNotNull().distinct().chunked(AT_ONCE)) {
            val found = data(ask("{ ${some.joinToString(" ") { "m$it: modFiles(modId:$it,gameId:$GAME_ID) { name version category date }" }} }") ?: return null)
            for (id in some) {
                val list = found.optJSONArray("m$id") ?: continue
                files[id] = (0 until list.length()).map { fileOf(list.getJSONObject(it), id) }
            }
        }
        val out = HashMap<String, ModUpdate>()
        for (mod in mods) {
            val page = pageOf[mod.key] ?: continue
            val mine = own[sums[mod.key]]
            val has = mine?.version?.let(::versionIn) ?: mod.version ?: continue
            val newest = newestOf(files[page].orEmpty(), mine?.name ?: mod.file.name, mine?.date) ?: continue
            out[mod.key] = ModUpdate(mod.file.name, has, newest, ModPage(true, page))
        }
        out
    }.getOrNull()

    /**
     * A page can have files of several mods, so the version of the page itself says little. What counts is the current file
     * with the same name, or the one that took its place: one that was not there yet when the installed one came.
     */
    private fun newestOf(files: List<NexusFile>, fileName: String, date: Long?): String? {
        val current = files.filter { it.current }
        val same = current.filter { nameOf(it.name) == nameOf(fileName) }
        val after = same.ifEmpty {
            current.filter { new -> files.none { nameOf(it.name) == nameOf(new.name) && (date == null || it.date <= date) } }
        }
        return after.mapNotNull { versionIn(it.version) }.reduceOrNull { best, next -> if (newer(next, best)) next else best }
    }

    private fun fileOf(from: JSONObject, mod: String) = NexusFile(
        mod, from.optString("name"), from.optString("version"), from.optString("category") in setOf("MAIN", "UPDATE"), from.optLong("date")
    )

    private fun data(text: String): JSONObject = JSONObject(text).getJSONObject("data")

    private fun md5(file: File): String {
        val sum = MessageDigest.getInstance("MD5")
        file.inputStream().use { input ->
            val part = ByteArray(1 shl 16)
            while (true) {
                val n = input.read(part)
                if (n < 0) break
                sum.update(part, 0, n)
            }
        }
        return sum.digest().joinToString("") { "%02x".format(it) }
    }

    /** `releases/latest` leads to the page of the newest release, whose tag is its last part. This has no hourly limit. */
    private fun askGitHub(page: ModPage): String? {
        var address = "${page.url}/releases/latest"
        repeat(3) { // a project that was renamed leads on first
            val (code, next) = ask(address) { it.responseCode to it.getHeaderField("Location").orEmpty() } ?: return null
            if (code == HttpURLConnection.HTTP_NOT_FOUND || code == HttpURLConnection.HTTP_OK) return ""
            if (code !in 300..399) return null
            if ("/releases/tag/" in next) return runCatching { URLDecoder.decode(next.substringAfter("/releases/tag/"), "UTF-8") }.getOrDefault("")
            if (!next.startsWith("https://github.com/") || !next.endsWith("/releases/latest")) return ""
            address = next
        }
        return ""
    }

    private fun askNexus(question: String): String? = ask(NEXUS_API, JSONObject().put("query", question).toString()) { c ->
        if (c.responseCode != HttpURLConnection.HTTP_OK) null
        else c.inputStream.use { input ->
            val out = ByteArrayOutputStream()
            val part = ByteArray(8192)
            while (out.size() <= MAX_ANSWER) {
                val n = input.read(part)
                if (n < 0) break
                out.write(part, 0, n)
            }
            out.toString("UTF-8")
        }
    }

    private fun <T> ask(address: String, body: String? = null, read: (HttpURLConnection) -> T?): T? {
        var conn: HttpURLConnection? = null
        return try {
            conn = URL(address).openConnection() as HttpURLConnection
            conn.connectTimeout = TIMEOUT_MS
            conn.readTimeout = TIMEOUT_MS
            conn.instanceFollowRedirects = false
            conn.setRequestProperty("User-Agent", "OpenBros-Android")
            if (body == null) {
                conn.requestMethod = "HEAD"
            } else {
                conn.requestMethod = "POST"
                conn.doOutput = true
                conn.setRequestProperty("Content-Type", "application/json")
                conn.outputStream.use { it.write(body.toByteArray()) }
            }
            read(conn)
        } catch (_: Exception) {
            null
        } finally {
            conn?.disconnect()
        }
    }
}
