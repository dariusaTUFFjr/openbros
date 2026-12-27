package org.openbros.android.launcher

import java.io.File

/** [breaks]: the game refuses to start or crashes. [missing]: the id of what is needed and not on. */
class ModIssue(val text: String, val breaks: Boolean, val missing: String? = null)

/** Finds mods that do not go together, by what the mods say themselves. It only tells: what to do about it is up to the player. */
class ModCompat(private val mods: List<BBModEntry>, private val rules: Map<String, ModRules>, dlcs: List<BBDlcStatus>) {
    private val byFile = mods.associateBy { it.fileName }
    private val dlcIds = dlcs.filter { it.installed }.mapNotNullTo(HashSet()) { DLC_IDS[it.archiveName] }
    private val dlcNames = dlcs.associate { DLC_IDS[it.archiveName] to it.displayName }
    private val on: Set<String> = mods.filter { it.enabled }.mapTo(LinkedHashSet()) { it.fileName }

    private fun of(file: String) = rules[file] ?: ModRules()
    private fun name(file: String) = byFile[file]?.displayName ?: file

    /** A mod that is on says nothing readable: it may be the one that seems to be missing. */
    private val unsure = on.any { of(it).hidden }

    private val big: Set<String> = ModPacks.active(on.mapNotNull(byFile::get)).mapTo(HashSet()) { it.mods.first().id }
    private fun isBig(file: String) = byFile[file]?.ids.orEmpty().any { it in big }

    /** The big mods that are on, with what they need. */
    private fun mainParts(): Set<String> {
        val ids = ModPacks.active(on.mapNotNull(byFile::get)).flatMap { it.mods }.map { it.id }
        return on.filterTo(HashSet()) { file -> byFile[file]?.ids.orEmpty().any { it in ids } }
    }

    fun issues(): List<ModIssue> {
        val main = mainParts()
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
            out += ModIssue("${name(newest)} is there ${same.size} times: only one can be on.", true)
        }

        for (file in on) {
            val rule = of(file)
            for (need in rule.needs) {
                if (need.id in rule.ids || need.id == "vanilla") continue
                if (need.id.startsWith("dlc_")) {
                    if (need.id !in dlcIds) out += ModIssue("${name(file)} needs the expansion ${dlcNames[need.id] ?: need.id.removePrefix("dlc_")}.", true, need.id)
                    continue
                }
                val present = here[need.id].orEmpty()
                if (present.any { need.matches(of(it).ids.getValue(need.id)) }) continue
                val spare = mods.map { it.fileName }.any { it !in on && of(it).ids[need.id]?.let(need::matches) == true }
                val what = nameOfId(need.id) + if (need.version != null) " ${words(need.op)}${need.version}" else ""
                out += ModIssue(
                    when {
                        present.isNotEmpty() -> "${name(file)} needs $what. You have ${of(present.first()).ids[need.id]}."
                        spare -> "${name(file)} needs $what, which is switched off."
                        unsure -> "${name(file)} needs $what. OpenBros did not find it, but cannot read all of your mods."
                        else -> "${name(file)} needs $what, which is missing."
                    },
                    present.isNotEmpty() || spare || !unsure, need.id.takeIf { present.isEmpty() },
                )
            }
            for (bad in rule.conflicts) for (other in here[bad.id].orEmpty()) {
                if (other == file || !bad.matches(of(other).ids.getValue(bad.id))) continue
                out += clash(file, other, bad.reason)
            }
            for ((start, reason) in rule.badFiles) for (other in on) if (other != file && other.startsWith(start, ignoreCase = true)) out += clash(file, other, reason)
            for (known in rule.known) for (other in on) if (other != file && other !in main) trouble(file, other, known, here.keys)?.let { out += it }
        }
        return out.distinctBy { it.text }
    }

    private fun clash(file: String, other: String, reason: String): ModIssue {
        val end = if (reason.isEmpty()) "" else " $reason"
        if (isBig(file) && isBig(other)) return ModIssue("${name(file)} and ${name(other)} do not work together. Pick the profile of one of them.", true)
        return ModIssue("${name(file)} does not work with ${name(other)}.$end", true)
    }

    private fun trouble(file: String, other: String, known: KnownTrouble, on: Set<String>): ModIssue? {
        val version = of(other).ids[known.id]
        val byScripts = known.kind == Trouble.BREAKS && known.files.isNotEmpty()
        val found = if (byScripts) of(other).scripts.containsAll(known.files) else version != null
        if (!found) return null
        val end = if (known.advice.isEmpty()) "" else " ${known.advice}"
        return when (known.kind) {
            Trouble.INCLUDED -> ModIssue("${name(other)} is already part of ${name(file)}.", true)
            Trouble.ODD -> ModIssue("${name(other)} can behave oddly with ${name(file)}.$end", false)
            Trouble.ONLY_VERSIONS ->
                if (known.files.any { compareModVersions(full(it), full(version.orEmpty())) == 0 }) null
                else ModIssue("${name(other)} works with ${name(file)} only in version ${known.files.joinToString(" or ")}.", true)
            Trouble.NEEDS_PATCH -> if (known.patch != null && known.patch in on) null else ModIssue("${name(other)} needs a patch for ${name(file)}: ${known.advice}", false)
            Trouble.BREAKS ->
                if (known.version != null && version != null && compareModVersions(full(version), full(known.version)) > 0) {
                    ModIssue("An older ${name(other)} did not work with ${name(file)}. Yours is newer and may work.$end", false)
                } else {
                    ModIssue("${name(other)} does not work with ${name(file)}.$end", true)
                }
        }
    }

    /** `1.2` as `1.2.0`: that is how Legends compares them. */
    private fun full(version: String): String {
        val numbers = version.substringBefore('-')
        return numbers + ".0".repeat((2 - numbers.count { it == '.' }).coerceAtLeast(0)) + version.drop(numbers.length)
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
        private val DLC_IDS = mapOf(
            "data_003.dat" to "dlc_lindwurm", "data_004.dat" to "dlc_unhold", "data_006.dat" to "dlc_wildmen",
            "data_008.dat" to "dlc_desert", "data_010.dat" to "dlc_paladins",
        )

        /** Reads the zips: not for the main thread. */
        fun of(installDir: File, mods: List<BBModEntry>, dlcs: List<BBDlcStatus>): ModCompat =
            ModCompat(mods, mods.associate { it.fileName to ModRulesReader.read(File(installDir, "data/${it.fileName}")) }, dlcs)
    }
}
