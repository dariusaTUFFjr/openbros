package org.openbros.android.launcher

import java.io.File
import java.util.concurrent.ConcurrentHashMap

/** A mod that a big one needs. It is found by the [id] that it registers, or by its [script] if that is compiled. */
class PackMod(val name: String, val id: String, val script: String)

/**
 * A big mod with what it asked for when this was written. The first of [mods] is the mod itself. If its zip can be read,
 * what that asks for counts instead: see [ModPacks.check] and [ModPacks.choose].
 */
class ModPack(
    val name: String, val mods: List<PackMod>, val archives: List<String>,
    /** What its zips register besides, for themselves. */
    val helpers: Set<String> = emptySet(),
)

enum class PartState { ON, OFF, MISSING }

class PackPart(val name: String, val state: PartState)

/** [parts] in the order of the pack. */
class PackCheck(val pack: ModPack, val parts: List<PackPart>) {
    val problems: Int get() = parts.count { it.state != PartState.ON }
}

object ModPacks {
    private const val PRELOAD = "scripts/!mods_preload/"
    private val MODERN_HOOKS = PackMod("Modern Hooks", "mod_modern_hooks", "mod_modern_hooks.nut")
    private val MSU = PackMod("Modding Standards & Utilities (MSU)", "mod_msu", "msu.nut")

    /** Both big mods ask for the same expansions. */
    private val EXPANSIONS = listOf("data_003.dat", "data_004.dat", "data_006.dat", "data_008.dat", "data_010.dat")

    val LEGENDS = ModPack(
        "Legends",
        listOf(
            PackMod("Legends", "mod_legends", "register_legends.nut"),
            PackMod("Legends Assets", "mod_legends_assets", "mod_legends_assets.nut"),
            MSU,
            MODERN_HOOKS,
        ),
        EXPANSIONS,
        setOf("mod_hooks", "mod_legends_compat_check", "mod_legends_load_order_fix"),
    )

    val REFORGED = ModPack(
        "Reforged",
        listOf(
            PackMod("Reforged Core", "mod_reforged", "mod_reforged.nut"),
            PackMod("Reforged Assets", "mod_reforged_assets", "mod_reforged_assets/mod_reforged_assets_registration.nut"),
            MSU,
            MODERN_HOOKS,
            PackMod("Modular Vanilla", "mod_modular_vanilla", "mod_modular_vanilla.nut"),
            PackMod("Nested Tooltips", "mod_nested_tooltips", "mod_nested_tooltips.nut"),
            PackMod("Dynamic Perks", "mod_dynamic_perks", "dynamic_perks.nut"),
            PackMod("Dynamic Spawns", "mod_dynamic_spawns", "dynamic_spawns.nut"),
            PackMod("Item Tables", "mod_item_tables", "mod_item_tables.nut"),
            PackMod("Stack Based Skills", "mod_stack_based_skills", "mod_stack_based_skills.nut"),
            PackMod("Unified Perk Descriptions", "mod_upd", "upd_aa.nut"),
        ),
        EXPANSIONS,
    )

    private val ALL = listOf(LEGENDS, REFORGED)

    /**
     * The profile for a save that was made with these mods. One with other mods than those of Legends or Reforged belongs
     * to the player's own.
     */
    fun profileOf(ids: Set<String>): String {
        if (ids.all(::isGame)) return "Vanilla"
        val pack = packOf(ids)
        return if (pack != null && notIn(pack, ids).isEmpty()) pack.name else BBModManager.CUSTOM
    }

    private fun isGame(id: String) = id == "vanilla" || id.startsWith("dlc_")

    /** The big mod among [ids]. */
    fun packOf(ids: Set<String>): ModPack? = ALL.firstOrNull { it.mods.first().id in ids }

    /** The mods of [ids] that [pack] does not have. */
    fun notIn(pack: ModPack, ids: Set<String>): List<String> =
        ids.filter { id -> !isGame(id) && id !in pack.helpers && pack.mods.none { it.id == id } && id !in inUse[pack.name].orEmpty() }.sorted()

    /** What each profile has on: more than [ModPack.mods] if its big mod asks for more. */
    private val inUse = ConcurrentHashMap<String, Set<String>>()

    fun of(profile: String): ModPack? = ALL.firstOrNull { it.name.equals(profile, ignoreCase = true) }

    /** The ids of the mods above that have one of these [scripts], whose names have no ending. */
    fun idsByScript(scripts: Set<String>): Set<String> =
        ALL.flatMap { it.mods }.filter { PRELOAD + it.script.removeSuffix(".nut") in scripts }.mapTo(LinkedHashSet()) { it.id }

    /** Without a version, so that it reads the same after an update. */
    fun nameOf(ids: Set<String>): String? {
        val pack = ALL.firstOrNull { it.mods.any { mod -> mod.id in ids } } ?: return null
        // A mod that only brings one of them along has a name of its own.
        if (ids.any { id -> !isGame(id) && id !in pack.helpers && ALL.none { p -> p.mods.any { it.id == id } } }) return null
        return pack.mods.first { it.id in ids }.name
    }

    /**
     * The zips that a pack plays with, by their names: its mods, and what those ask for themselves. Of two versions of a
     * mod only the newer one, because together they stop the game.
     */
    private fun choose(pack: ModPack, zips: Map<File, ModFacts>): Set<String> {
        val main = pack.mods.first()
        val rivals = ALL.filter { it !== pack }.map { it.mods.first().id }
        val own = pack.mods.mapTo(HashSet(pack.helpers)) { it.id }
        val chosen = LinkedHashSet<File>()
        for (part in pack.mods) {
            if (part !== main && chosen.any { part.id in zips.getValue(it).ids }) continue
            // Rather the mod alone than another mod that brings it along.
            val alone = if (part === main) emptyMap() else zips.filterValues { f -> f.ids.all { it in own || isGame(it) } }
            (newest(part.id, alone) ?: newest(part.id, zips.filterValues { f -> rivals.none { it in f.ids } }))?.let { chosen += it }
        }
        fun brought() = chosen.flatMapTo(HashSet()) { zips.getValue(it).ids }
        val asked = HashSet<String>()
        while (true) {
            val here = brought()
            val need = chosen.flatMap { zips.getValue(it).needs }
                .firstOrNull { !isGame(it.id) && it.id !in here && asked.add(it.id) } ?: break
            // Not one that has the other big mod, or something that is on already, inside it.
            newest(need.id, zips.filterValues { f -> rivals.none { it in f.ids } && f.ids.none { it in here && it != ModRulesReader.OLD_HOOKS } }, need)
                ?.let { chosen += it }
        }
        inUse[pack.name] = brought()
        return chosen.mapTo(HashSet()) { it.name }
    }

    /** [choose] for the pack of [profile], or null. All are worked out, for [profileOf]. */
    fun chosenFor(profile: String, zips: Map<File, ModFacts>): Set<String>? {
        val each = ALL.associateWith { choose(it, zips) }
        return of(profile)?.let(each::getValue)
    }

    /** The newest zip with the mod [id], and if possible one that [need] is content with. */
    private fun newest(id: String, zips: Map<File, ModFacts>, need: ModRule? = null): File? {
        val all = zips.filterValues { id in it.ids }
        val fitting = if (need == null) all else all.filterValues { f -> f.versions[id]?.let(need::matches) == true }
        val files = fitting.ifEmpty { all }.keys
        if (files.size < 2) return files.firstOrNull()
        // What the mods say themselves, or else what their files are called.
        val own = files.associateWith { zips.getValue(it).versions[id] }
        val byVersion = if (own.values.all { it != null }) {
            Comparator<File> { a, b -> compareModVersions(own.getValue(a)!!, own.getValue(b)!!) }
        } else {
            compareBy(VERSIONS) { versionOf(it.name) }
        }
        return files.maxWithOrNull(byVersion.thenBy { it.lastModified() }.thenBy { it.name })
    }

    /** The mods that [pack] needs, by id and name. Its own scripts know that better than the list here, if they can be read. */
    private fun needed(pack: ModPack, mods: List<BBModEntry>): Map<String, String> {
        val main = pack.mods.first()
        val said = LinkedHashMap<String, String>()
        said[main.id] = main.name
        said[MODERN_HOOKS.id] = MODERN_HOOKS.name // the others are registered with it, which goes without saying
        val open = ArrayDeque(listOf(main.id))
        while (open.isNotEmpty()) {
            val id = open.removeFirst()
            val from = mods.filter { id in it.ids }.let { all -> all.firstOrNull { it.enabled } ?: all.firstOrNull() } ?: continue
            for (need in from.needs) {
                // Modern Hooks stands in for the old hooks.
                val wanted = if (need.id == ModRulesReader.OLD_HOOKS) ModRulesReader.MODERN_HOOKS else need.id
                if (isGame(wanted) || wanted in said) continue
                said[wanted] = nameOfId(wanted) ?: mods.firstOrNull { wanted in it.ids }?.displayName ?: wanted
                open += wanted
            }
        }
        val more = mods.any { main.id in it.ids && it.needs.any { n -> !isGame(n.id) && n.id != ModRulesReader.OLD_HOOKS && n.id != ModRulesReader.MODERN_HOOKS } }
        return if (more) said else pack.mods.associate { it.id to it.name }
    }

    private val NEXUS = Regex("""-\d+-(\d+(?:-\d+)*)-\d{9,}(?: ?\(\d+\))?\.zip$""", RegexOption.IGNORE_CASE)
    private val VERSION = Regex("""[-_ ]v?(\d+(?:[.-]\d+)+)""")

    /** The numbers in a file name, as in `mod_msu-1.9.0.zip` and in `MSU-479-1-9-0-1750000000.zip` from Nexus. */
    fun versionOf(fileName: String): List<Long> =
        (NEXUS.find(fileName) ?: VERSION.find(fileName))?.groupValues?.get(1)?.split('.', '-')?.map { it.toLongOrNull() ?: 0L }.orEmpty()

    private val VERSIONS = Comparator<List<Long>> { a, b ->
        (0 until maxOf(a.size, b.size)).map { a.getOrElse(it) { 0L }.compareTo(b.getOrElse(it) { 0L }) }.firstOrNull { it != 0 } ?: 0
    }

    /**
     * What the profile's pack needs and what of it is there. In the player's own profile this is about each big mod
     * that is on there.
     */
    fun check(profile: String, mods: List<BBModEntry>, dlcs: List<BBDlcStatus>): List<PackCheck> {
        val preset = of(profile)
        val packs = if (preset != null) listOf(preset) else active(mods.filter { it.enabled })
        return packs.map { pack ->
            val parts = needed(pack, mods).map { (id, name) ->
                val found = mods.filter { id in it.ids }
                PackPart(
                    name,
                    if (found.any { it.enabled }) PartState.ON else if (found.isNotEmpty()) PartState.OFF else PartState.MISSING,
                )
            }
            val archives = dlcs.filter { it.archiveName in pack.archives }
                .map { PackPart(it.displayName, if (it.installed) PartState.ON else PartState.MISSING) }
            PackCheck(pack, parts + archives)
        }
    }

    /** The packs whose own mod is among [mods]. */
    fun active(mods: List<BBModEntry>): List<ModPack> = ALL.filter { pack -> mods.any { pack.mods.first().id in it.ids } }

    fun nameOfId(id: String): String? = ALL.flatMap { it.mods }.firstOrNull { it.id == id }?.name
}
