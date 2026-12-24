package org.openbros.android.launcher

import java.io.File
import java.util.concurrent.ConcurrentHashMap
import java.util.zip.ZipFile

/** A mod that a big one needs. It is found by the script that registers it: download sites rename the zips. */
class PackMod(val name: String, val id: String, val script: String)

/** A big mod with everything that it asks for when the game starts. The first of [mods] is the mod itself. */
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
    private val SCRIPTS = ALL.flatMap { it.mods }.map { it.script }.distinct()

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
        ids.filter { id -> !isGame(id) && id !in pack.helpers && pack.mods.none { it.id == id } }.sorted()

    fun of(profile: String): ModPack? = ALL.firstOrNull { it.name.equals(profile, ignoreCase = true) }

    private val known = ConcurrentHashMap<String, Set<String>>()

    /** Which of the scripts above a zip has. */
    fun scriptsIn(zip: File): Set<String> = known.getOrPut("${zip.path}|${zip.length()}|${zip.lastModified()}") {
        runCatching {
            ZipFile(zip).use { z -> SCRIPTS.filterTo(HashSet()) { z.getEntry(PRELOAD + it) != null } }
        }.getOrDefault(emptySet())
    }

    /** Without a version, so that it reads the same after an update. */
    fun nameOf(scripts: Set<String>): String? = ALL.flatMap { it.mods }.firstOrNull { it.script in scripts }?.name

    /**
     * The zips that a pack plays with, by their names. Of two versions of a mod only the newer one: together they
     * stop the game.
     */
    fun choose(pack: ModPack, zips: Map<File, Set<String>>): Set<String> = pack.mods.mapNotNullTo(HashSet()) { part ->
        val files = zips.filterValues { part.script in it }.keys
        if (files.size < 2) return@mapNotNullTo files.firstOrNull()?.name
        // What the mods say themselves, or else what their files are called.
        val own = files.associateWith { ModRulesReader.read(it).ids[part.id] }
        val byVersion = if (own.values.all { it != null }) {
            Comparator<File> { a, b -> compareModVersions(own.getValue(a)!!, own.getValue(b)!!) }
        } else {
            compareBy(VERSIONS) { versionOf(it.name) }
        }
        files.maxWithOrNull(byVersion.thenBy { it.lastModified() }.thenBy { it.name })?.name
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
            val parts = pack.mods.map { part ->
                val found = mods.filter { part.script in it.scripts }
                PackPart(
                    part.name,
                    if (found.any { it.enabled }) PartState.ON else if (found.isNotEmpty()) PartState.OFF else PartState.MISSING,
                )
            }
            val archives = dlcs.filter { it.archiveName in pack.archives }
                .map { PackPart(it.displayName, if (it.installed) PartState.ON else PartState.MISSING) }
            PackCheck(pack, parts + archives)
        }
    }

    /** The packs whose own mod is among [mods]. */
    fun active(mods: List<BBModEntry>): List<ModPack> = ALL.filter { pack -> mods.any { pack.mods.first().script in it.scripts } }

    fun nameOfId(id: String): String? = ALL.flatMap { it.mods }.firstOrNull { it.id == id }?.name
}
