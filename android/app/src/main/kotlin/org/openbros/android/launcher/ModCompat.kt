package org.openbros.android.launcher

import java.io.File

/** [breaks]: the game refuses to start or crashes. [switches]: which zips (true is on) would settle it, if any. */
class ModIssue(val text: String, val breaks: Boolean, val switches: Map<String, Boolean> = emptyMap(), val aboutPart: String? = null)

/** [changes]: a line for each mod that would be switched. [left]: what stays. */
class ModFix(val on: Set<String>, val changes: List<String>, val left: List<ModIssue>)

/** Finds mods that do not go together, by what the mods say themselves. */
class ModCompat(private val mods: List<BBModEntry>, private val rules: Map<String, ModRules>, dlcs: List<BBDlcStatus>) {
    private val byFile = mods.associateBy { it.fileName }
    private val dlcIds = dlcs.filter { it.installed }.mapNotNullTo(HashSet()) { DLC_IDS[it.archiveName] }
    private val dlcNames = dlcs.associate { DLC_IDS[it.archiveName] to it.displayName }
    val enabled: Set<String> = mods.filter { it.enabled }.mapTo(LinkedHashSet()) { it.fileName }

    private fun of(file: String) = rules[file] ?: ModRules()
    private fun name(file: String) = byFile[file]?.displayName ?: file

    /** The mods of the big ones that are on. These are never switched off. */
    private fun mainParts(on: Set<String>): Set<String> {
        val scripts = ModPacks.active(on.mapNotNull(byFile::get)).flatMap { it.mods }.map { it.script }
        return on.filterTo(HashSet()) { file -> byFile[file]?.scripts.orEmpty().any { it in scripts } }
    }

    fun issues(on: Set<String> = enabled, keepOff: Set<String> = emptySet()): List<ModIssue> {
        val main = mainParts(on)
        val out = ArrayList<ModIssue>()
        val here = HashMap<String, MutableList<String>>() // id to the zips with it
        for (file in on) for (id in of(file).ids.keys) here.getOrPut(id) { ArrayList() } += file

        val twice = here.filter { it.key != ModRulesReader.OLD_HOOKS && it.value.size > 1 }.values.map { it.toSet() }.distinct()
        for (files in twice) {
            // Only a zip that is another version of the same mod, not one that has the mod inside it.
            val same = files.groupBy { of(it).ids.keys }.values.firstOrNull { it.size > 1 }
            if (same == null) {
                out += ModIssue("${files.joinToString(" and ", transform = ::name)} contain the same mod.", true)
                continue
            }
            val id = of(same.first()).ids.keys.first()
            val newest = same.sortedWith { a, b -> compareModVersions(of(b).ids.getValue(id), of(a).ids.getValue(id)) }.first()
            out += ModIssue("${name(newest)} is there ${same.size} times: only one can be on.", true, same.filter { it != newest }.associateWith { false })
        }

        for (file in on) {
            val rule = of(file)
            for (need in rule.needs) {
                if (need.id in rule.ids || need.id == "vanilla") continue
                if (need.id.startsWith("dlc_")) {
                    if (need.id !in dlcIds) out += ModIssue("${name(file)} needs the expansion ${dlcNames[need.id] ?: need.id.removePrefix("dlc_")}.", true, offUnlessMain(file, main), need.id)
                    continue
                }
                val present = here[need.id].orEmpty()
                if (present.any { need.matches(of(it).ids.getValue(need.id)) }) continue
                val spare = mods.map { it.fileName }.filter { it !in on && it !in keepOff && of(it).ids[need.id]?.let(need::matches) == true }
                    .sortedWith { a, b -> compareModVersions(of(b).ids.getValue(need.id), of(a).ids.getValue(need.id)) }.firstOrNull()
                val what = nameOfId(need.id) + if (need.version != null) " ${words(need.op)}${need.version}" else ""
                val switches = if (spare != null) mapOf(spare to true) + present.associateWith { false } else offUnlessMain(file, main)
                out += ModIssue(
                    when {
                        present.isNotEmpty() -> "${name(file)} needs $what. You have ${of(present.first()).ids[need.id]}."
                        spare != null -> "${name(file)} needs $what, which is switched off."
                        else -> "${name(file)} needs $what, which is missing."
                    },
                    true, switches, need.id.takeIf { present.isEmpty() },
                )
            }
            for (bad in rule.conflicts) for (other in here[bad.id].orEmpty()) {
                if (other == file || !bad.matches(of(other).ids.getValue(bad.id))) continue
                out += clash(file, other, main, bad.reason)
            }
            for ((start, reason) in rule.badFiles) for (other in on) if (other != file && other.startsWith(start)) out += clash(file, other, main, reason)
            for (known in rule.known) for (other in on) if (other != file && other !in main) trouble(file, other, known)?.let { out += it }
        }
        return out.distinctBy { it.text }
    }

    private fun offUnlessMain(file: String, main: Set<String>) = if (file in main) emptyMap() else mapOf(file to false)

    private fun clash(file: String, other: String, main: Set<String>, reason: String): ModIssue {
        val a = file in main
        val b = other in main
        val end = if (reason.isEmpty()) "" else " $reason"
        if (a && b) return ModIssue("${name(file)} and ${name(other)} do not work together. Pick the profile of one of them.", true)
        // Between two small mods the player has to choose.
        return ModIssue(
            "${name(file)} does not work with ${name(other)}.$end" + if (!a && !b) " Switch one of them off." else "",
            true, if (a) mapOf(other to false) else if (b) mapOf(file to false) else emptyMap(),
        )
    }

    private fun trouble(file: String, other: String, known: KnownTrouble): ModIssue? {
        val version = of(other).ids[known.id]
        val found = if (known.files.isNotEmpty()) of(other).scripts.containsAll(known.files) else version != null
        if (!found) return null
        val end = if (known.advice.isEmpty()) "" else " ${known.advice}"
        val off = mapOf(other to false)
        return when (known.kind) {
            Trouble.INCLUDED -> ModIssue("${name(other)} is already part of ${name(file)}.", true, off)
            Trouble.ODD -> ModIssue("${name(other)} can behave oddly with ${name(file)}.$end", false)
            Trouble.NEEDS_PATCH -> ModIssue("${name(other)} needs a patch for ${name(file)}: ${known.advice}", false)
            Trouble.BREAKS ->
                if (known.version != null && version != null && compareModVersions(full(version), full(known.version)) > 0) {
                    ModIssue("An older ${name(other)} did not work with ${name(file)}. Yours is newer and may work.$end", false)
                } else {
                    ModIssue("${name(other)} does not work with ${name(file)}.$end", true, off)
                }
        }
    }

    /** `1.2` as `1.2.0`: that is how Legends compares them. */
    private fun full(version: String): String = version + ".0".repeat((2 - version.count { it == '.' }).coerceAtLeast(0))

    /**
     * What can be settled by switching mods that are there. Null if nothing would be won. A mod that this switches off
     * is not switched on again, so it comes to an end.
     */
    fun fix(): ModFix? {
        val on = LinkedHashSet(enabled)
        val off = HashSet<String>()
        val why = LinkedHashMap<String, String>()
        val before = issues().count { it.breaks }
        repeat(MAX_ROUNDS) {
            val issue = issues(on, off).firstOrNull { it.breaks && it.switches.isNotEmpty() } ?: return@repeat
            for ((file, state) in issue.switches) {
                if (state) on += file else { on -= file; off += file }
                why[file] = issue.text
            }
        }
        val left = issues(on, off)
        val changed = why.keys.filter { (it in on) != (it in enabled) }
        if (changed.isEmpty() || left.count { it.breaks } >= before) return null
        return ModFix(on, changed.map { "Switch ${if (it in on) "on" else "off"} ${name(it)}. ${why[it]}" }, left)
    }

    private fun nameOfId(id: String): String = ModPacks.nameOfId(id)
        ?: mods.firstOrNull { id in of(it.fileName).ids }?.displayName ?: id

    private fun words(op: String?) = when (op) {
        ">=" -> "from version "
        ">" -> "after version "
        "<" -> "before version "
        "<=" -> "up to version "
        "!", "!=" -> "other than version "
        else -> "version "
    }

    companion object {
        private const val MAX_ROUNDS = 40
        private val DLC_IDS = mapOf(
            "data_003.dat" to "dlc_lindwurm", "data_004.dat" to "dlc_unhold", "data_006.dat" to "dlc_wildmen",
            "data_008.dat" to "dlc_desert", "data_010.dat" to "dlc_paladins",
        )

        /** Reads the zips: not for the main thread. */
        fun of(installDir: File, mods: List<BBModEntry>, dlcs: List<BBDlcStatus>): ModCompat =
            ModCompat(mods, mods.associate { it.fileName to ModRulesReader.read(File(installDir, "data/${it.fileName}")) }, dlcs)
    }
}
