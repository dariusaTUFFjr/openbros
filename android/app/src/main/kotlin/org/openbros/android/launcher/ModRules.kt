package org.openbros.android.launcher

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.util.concurrent.ConcurrentHashMap
import java.util.zip.ZipFile

/** `mod_msu >= 1.9.0`. Without [op] any version counts. [reason]: what the mod's author says about it. */
class ModRule(val id: String, val op: String? = null, val version: String? = null, val reason: String = "") {
    fun matches(present: String): Boolean {
        if (op == null || version == null) return true
        val c = compareModVersions(present, version)
        return when (op) {
            ">" -> c > 0
            ">=" -> c >= 0
            "<" -> c < 0
            "<=" -> c <= 0
            "!", "!=" -> c != 0
            else -> c == 0
        }
    }
}

enum class Trouble {
    /** Known not to work. Versions after [KnownTrouble.version] may. */
    BREAKS,
    /** Works, with odd effects. */
    ODD,
    /** Already part of the big mod. */
    INCLUDED,
    /** Needs a patch from elsewhere, unless the mod [KnownTrouble.patch] is on. */
    NEEDS_PATCH,
    /** Works in the versions of [KnownTrouble.files] only. */
    ONLY_VERSIONS,
}

/** From the list that Legends keeps about other mods. By [id], or by [files] for mods that have no id. */
class KnownTrouble(
    val kind: Trouble, val id: String, val version: String? = null, val files: List<String> = emptyList(), val advice: String = "",
    val patch: String? = null,
)

/** What a mod's scripts say about it. Empty where they are compiled: then nothing is known, and nothing claimed. */
class ModRules(
    /** Id to version. A zip can have several. */
    val ids: Map<String, String> = emptyMap(),
    val needs: List<ModRule> = emptyList(),
    val conflicts: List<ModRule> = emptyList(),
    /** Start of a file name, and why that mod cannot be used. */
    val badFiles: Map<String, String> = emptyMap(),
    val known: List<KnownTrouble> = emptyList(),
    /** Its scripts without the ending. */
    val scripts: Set<String> = emptySet(),
    /** Some of what it says could not be read. */
    val hidden: Boolean = false,
    /** Where it says it is published, as MSU's update check is told. */
    val pages: Set<String> = emptySet(),
)

private val NUMBER = Regex("""^\s*(\d+(?:\.\d+)?)""")

/** As the game reads a number: `1.2b` is 1.2. */
private fun leading(version: String): Float = NUMBER.find(version)?.groupValues?.get(1)?.toFloatOrNull() ?: 0f

private val SEMVER = Regex("""^(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?$""")

/** As Modern Hooks compares them: `1.2.3-4` is a version, anything else a plain number, which counts as newer than any version. */
fun compareModVersions(a: String, b: String): Int {
    val x = SEMVER.find(a)
    val y = SEMVER.find(b)
    if (x == null || y == null) {
        if (x != null) return -1
        if (y != null) return 1
        return leading(a).compareTo(leading(b))
    }
    for (i in 1..3) {
        val c = (x.groupValues[i].toLongOrNull() ?: 0L).compareTo(y.groupValues[i].toLongOrNull() ?: 0L)
        if (c != 0) return c
    }
    val p = x.groupValues[4]
    val q = y.groupValues[4]
    if (p.isEmpty() || q.isEmpty()) return q.length.coerceAtMost(1) - p.length.coerceAtMost(1)
    val ps = p.split('.')
    val qs = q.split('.')
    for (i in 0 until minOf(ps.size, qs.size)) {
        val m = ps[i].toLongOrNull()
        val n = qs[i].toLongOrNull()
        val c = when {
            m != null && n != null -> m.compareTo(n)
            m != null -> -1
            n != null -> 1
            else -> ps[i].compareTo(qs[i])
        }
        if (c != 0) return c
    }
    return ps.size.compareTo(qs.size)
}

/**
 * Reads what mods declare to Modern Hooks (`require`, `conflictWith`) and to the older hooks (`mods_queue`), and the
 * lists of Legends and Reforged. This does not run the scripts: what is put together in unusual ways is left out.
 */
object ModRulesReader {
    private const val PRELOAD = "scripts/!mods_preload/"
    private const val MAX_FILE = 400_000
    private const val MAX_FILES = 60
    private val cache = ConcurrentHashMap<String, ModRules>()

    fun read(zip: File): ModRules = cache.getOrPut("${zip.path}|${zip.length()}|${zip.lastModified()}") {
        runCatching { load(zip) }.getOrElse { ModRules(hidden = true) }
    }

    private fun load(zip: File): ModRules = ZipFile(zip).use { z ->
        val names = z.entries().asSequence().filter { !it.isDirectory }.map { it.name }
            .filter { it.endsWith(".nut") || it.endsWith(".cnut") }.toList()
        fun text(name: String): String? = z.getEntry(name)?.let { e -> z.getInputStream(e).use(::limited) }
        val (preload, config) = names.filter { it.startsWith(PRELOAD) || it.startsWith("scripts/config/") }.partition { it.startsWith(PRELOAD) }
        val first = (preload + config).filter { it.endsWith(".nut") }.take(MAX_FILES)
        val texts = first.mapNotNull(::text).map(::withoutComments)
        // Their lists of other mods are in files of their own.
        val lists = texts.flatMap { INCLUDE.findAll(it).map { m -> m.groupValues[1].removeSuffix(".nut") + ".nut" } }
            .filter { "conflict" in it.lowercase() || "compat" in it.lowercase() }.distinct().take(MAX_FILES)
            .mapNotNull(::text).map(::withoutComments)
        val scripts = names.filter { it.startsWith("scripts/") }.mapTo(HashSet()) { it.substringBeforeLast('.') }
        val rules = parse(texts + lists, scripts)
        val hidden = rules.ids.isEmpty() && preload.isNotEmpty()
        ModRules(rules.ids, rules.needs, rules.conflicts, rules.badFiles, rules.known, scripts, hidden, rules.pages)
    }

    /** What a zip says about a size can be wrong. */
    private fun limited(input: InputStream): String? {
        val out = ByteArrayOutputStream()
        val part = ByteArray(1 shl 14)
        while (true) {
            val n = input.read(part)
            if (n < 0) return out.toString("UTF-8")
            out.write(part, 0, n)
            if (out.size() > MAX_FILE) return null
        }
    }

    /** What a string has between its quotes. */
    private const val INNER = """[^"\\]*+(?:\\.[^"\\]*+)*+"""
    private val INCLUDE = Regex("""include\s*\(\s*"([^"]+)"""")
    private val REGISTER = Regex("""(?:Hooks\s*\.\s*register|(?<![\w.])(?:::)?mods_registerMod)\s*\(""")
    private val NEEDS = Regex("""\.\s*require\s*\(""")
    private val CONFLICTS = Regex("""\.\s*conflictWith\s*\(""")
    private val QUEUE = Regex("""(?<!\w)mods_queue\s*\(""")
    private val KNOWN = Regex("""Compat\s*\.\s*(HardIncompat|SoftIncompat|IncompatButPatched|IncompatNotRegistered|OtherVersionCompat)\s*\.\s*add\s*\(""")
    private val SOURCE = Regex("""\.\s*addModSource\s*\(""")
    private val INCLUDED = Regex("""Compat\s*\.\s*Integrated\s*<-\s*\[""")
    private val TABLE = Regex("""(?<![\w.:])(?:local\s++(\w++)\s*+=\s*+)?(?:::)?([\w.]++)\s*+(?:<-|=)\s*+\{""")
    private val FIELD = Regex("""(?<![\w.])(\w++)\s*+=\s*+(?:"([^"\\]*+)"|([\d.]++))""")
    private val VALUE = Regex("""(?<![\w.:])(local\s++)?(?:::)?([\w.]++)\s*+(?:<-|=)\s*+(?:"([^"\\]*+)"|([\d.]++))""")
    private val LITERAL = Regex(""""($INNER)"""")
    private val PAIR = Regex("""(?<!\?\s{0,8})"($INNER)"\s*+:\s*+"($INNER)"""")
    private val JOINED = Regex(""""\s*+\+\s*+"""")
    private val NEW_RULE = Regex("""^(\w+)(?:\s+(>=|<=|==|!=|=|>|<|!)\s*([^\s\[(]+))?\s*(?:\(.+?\))?\s*(?:\[(.+)\])?$""")
    private val OLD_RULE = Regex("""^([!<>])?\s*(\w+)\s*(?:\(\s*([<>]=?|==?|!=)?\s*([\w.+-]+)\s*\))?$""")
    private val OPPOSITE = mapOf("" to "!=", "=" to "!=", "==" to "!=", "!=" to "=", ">=" to "<", ">" to "<=", "<=" to ">", "<" to ">=")

    internal fun parse(sources: List<String>, scripts: Set<String> = emptySet()): ModRules {
        val values = HashMap<String, String>()
        val texts = sources.map { it.replace(JOINED, "") }
        // The same local name can stand for something else in the next file.
        val locals = texts.map { t ->
            val own = HashMap<String, String>()
            for (m in VALUE.findAll(t)) {
                (if (m.groupValues[1].isEmpty()) values else own).putIfAbsent(m.groupValues[2], m.groupValues[3] + m.groupValues[4])
            }
            for (m in TABLE.findAll(t)) {
                val body = inside(t, m.range.last) ?: continue
                for (f in FIELD.findAll(topLevel(body))) {
                    val value = f.groupValues[2] + f.groupValues[3]
                    values["${m.groupValues[2]}.${f.groupValues[1]}"] = value
                    own["${m.groupValues[2]}.${f.groupValues[1]}"] = value
                    if (m.groupValues[1].isNotEmpty()) own["${m.groupValues[1]}.${f.groupValues[1]}"] = value
                }
            }
            own
        }
        var own: Map<String, String> = emptyMap()
        val ids = LinkedHashMap<String, String>()
        val needs = ArrayList<ModRule>()
        val conflicts = ArrayList<ModRule>()
        val badFiles = LinkedHashMap<String, String>()
        val known = ArrayList<KnownTrouble>()
        val pages = LinkedHashSet<String>()

        fun value(expression: String): String? = expression.split('+').map { part ->
            val p = part.trim()
            LITERAL.matchEntire(p)?.groupValues?.get(1) ?: own[p] ?: values[p.removePrefix("::")] ?: p.takeIf { it.toFloatOrNull() != null } ?: return null
        }.joinToString("")

        for ((at, t) in texts.withIndex()) {
            own = locals[at]
            /** The strings of a call, also where they are in a list with a name. */
            fun strings(argument: String): List<String> {
                val named = argument.trim().takeIf { Regex("""\w+""").matches(it) }?.let { name ->
                    Regex("""local\s+$name\s*=\s*\[""").find(t)?.let { inside(t, it.range.last) }
                }
                return LITERAL.findAll(named ?: argument).map { it.groupValues[1].trim() }.toList()
            }
            fun calls(what: Regex) = what.findAll(t).mapNotNull { m -> inside(t, m.range.last)?.let { m to arguments(it) } }

            for ((m, args) in calls(REGISTER)) {
                val id = args.getOrNull(0)?.let(::value) ?: continue
                val version = args.getOrNull(1)?.let(::value) ?: continue
                if (id.isEmpty() || id == "vanilla") continue
                ids[id] = version
                needs += ModRule(if ("mods_registerMod" in m.value) OLD_HOOKS else MODERN_HOOKS)
            }
            fun rules(what: Regex) = calls(what).flatMap { (_, args) -> args.flatMap(::strings) }.mapNotNull { rule ->
                rule.takeIf { it.length < 2000 }?.let(NEW_RULE::find)?.groupValues?.let { g ->
                    ModRule(g[1], g[2].ifEmpty { null }, g[3].ifEmpty { null }, g[4])
                }
            }
            needs += rules(NEEDS)
            conflicts += rules(CONFLICTS)
            // `GitHubTags` is for a project with several mods, whose newest release can be another's.
            for ((_, args) in calls(SOURCE)) if (!args.firstOrNull().orEmpty().endsWith("Tags")) args.getOrNull(1)?.let(::value)?.let { pages += it }
            for ((_, args) in calls(QUEUE)) {
                strings(args.getOrNull(1) ?: continue).flatMap { it.split(',') }.forEach { rule ->
                    val (mark, id, op, version) = (OLD_RULE.find(rule.trim()) ?: return@forEach).destructured
                    val asked = version.ifEmpty { null }
                    when {
                        mark.isEmpty() -> needs += ModRule(id, if (asked == null) null else op.ifEmpty { "=" }, asked)
                        mark == "!" -> conflicts += ModRule(id, if (asked == null) null else op.ifEmpty { "=" }, asked)
                        // Only the order matters, but if it is there it has to be this version.
                        asked != null -> conflicts += ModRule(id, OPPOSITE[op], asked)
                    }
                }
            }
            if ("enumerateFiles(\"data" in t) for (m in PAIR.findAll(t)) {
                if (m.groupValues[1].isNotBlank()) badFiles[m.groupValues[1]] = plain(m.groupValues[2])
            }
            for ((m, args) in calls(KNOWN)) {
                val id = args.getOrNull(0)?.let(::value) ?: continue
                fun advice(at: Int) = args.getOrNull(at)?.let(::value)?.let(::plain).orEmpty()
                known += when (m.groupValues[1]) {
                    "HardIncompat" -> KnownTrouble(Trouble.BREAKS, id, args.getOrNull(1)?.let(::value), advice = advice(2))
                    "SoftIncompat" -> KnownTrouble(Trouble.ODD, id, args.getOrNull(1)?.let(::value), advice = advice(2))
                    "IncompatButPatched" -> KnownTrouble(Trouble.NEEDS_PATCH, id, advice = advice(1), patch = args.getOrNull(2)?.let(::value))
                    "OtherVersionCompat" -> KnownTrouble(Trouble.ONLY_VERSIONS, id, files = strings(args.getOrNull(1) ?: continue))
                    else -> KnownTrouble(Trouble.BREAKS, id, files = strings(args.getOrNull(1) ?: continue).map { it.substringBefore('.') }, advice = advice(2))
                }
            }
            for (m in INCLUDED.findAll(t)) inside(t, m.range.last)?.let { list ->
                LITERAL.findAll(list).forEach { known += KnownTrouble(Trouble.INCLUDED, it.groupValues[1]) }
            }
        }
        return ModRules(ids, needs.distinctBy { listOf(it.id, it.op, it.version) }, conflicts, badFiles, known, scripts, pages = pages)
    }

    const val OLD_HOOKS = "mod_hooks"
    const val MODERN_HOOKS = "mod_modern_hooks"

    private fun plain(text: String) = text.replace("\\\"", "\"").replace(Regex("<[^>]*>|\\\\n"), " ").trim()

    /** Where the string that starts at [i] ends. */
    private fun endOfString(t: String, i: Int): Int {
        var j = i + 1
        while (j < t.length && t[j] != '"') j += if (t[j] == '\\') 2 else 1
        return minOf(j, t.length - 1)
    }

    internal fun withoutComments(t: String): String {
        val out = StringBuilder(t.length)
        var i = 0
        while (i < t.length) {
            when {
                t[i] == '"' -> { val e = endOfString(t, i); out.append(t, i, e + 1); i = e + 1 }
                t.startsWith("//", i) -> i = t.indexOf('\n', i).let { if (it < 0) t.length else it }
                t.startsWith("/*", i) -> i = t.indexOf("*/", i + 2).let { if (it < 0) t.length else it + 2 }
                else -> out.append(t[i++])
            }
        }
        return out.toString()
    }

    /** What is between the bracket at [open] and the one that closes it. */
    private fun inside(t: String, open: Int): String? {
        var depth = 0
        var i = open
        while (i < t.length) {
            when (t[i]) {
                '"' -> i = endOfString(t, i)
                '(', '[', '{' -> ++depth
                ')', ']', '}' -> if (--depth == 0) return t.substring(open + 1, i)
            }
            ++i
        }
        return null
    }

    private fun arguments(t: String): List<String> {
        val out = ArrayList<String>()
        var depth = 0
        var from = 0
        var i = 0
        while (i < t.length) {
            when (t[i]) {
                '"' -> i = endOfString(t, i)
                '(', '[', '{' -> ++depth
                ')', ']', '}' -> --depth
                ',' -> if (depth == 0) { out += t.substring(from, i); from = i + 1 }
            }
            ++i
        }
        if (t.substring(minOf(from, t.length)).isNotBlank()) out += t.substring(from)
        return out
    }

    /** Without what is in brackets of its own. */
    private fun topLevel(t: String): String {
        val out = StringBuilder()
        var depth = 0
        var i = 0
        while (i < t.length) {
            when (t[i]) {
                '"' -> { val e = endOfString(t, i); if (depth == 0) out.append(t, i, e + 1); i = e + 1; continue }
                '(', '[', '{' -> ++depth
                ')', ']', '}' -> --depth
                else -> if (depth == 0) out.append(t[i])
            }
            ++i
        }
        return out.toString()
    }
}
