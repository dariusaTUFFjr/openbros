package org.openbros.android.launcher

import java.io.File
import java.util.concurrent.ConcurrentHashMap
import java.util.zip.ZipFile

/** A mod that a big one needs. It is found by the script that registers it: download sites rename the zips. */
class PackMod(val name: String, val script: String)

/** A big mod with everything that it asks for when the game starts. The first of [mods] is the mod itself. */
class ModPack(val name: String, val mods: List<PackMod>, val archives: List<String>)

enum class PartState { ON, OFF, MISSING }

class PackPart(val name: String, val state: PartState)

/** [parts] in the order of the pack. */
class PackCheck(val pack: ModPack, val parts: List<PackPart>) {
    val problems: Int get() = parts.count { it.state != PartState.ON }
}

object ModPacks {
    private const val PRELOAD = "scripts/!mods_preload/"
    private val MODERN_HOOKS = PackMod("Modern Hooks", "mod_modern_hooks.nut")
    private val MSU = PackMod("Modding Standards & Utilities (MSU)", "msu.nut")

    /** Both big mods ask for the same expansions. */
    private val EXPANSIONS = listOf("data_003.dat", "data_004.dat", "data_006.dat", "data_008.dat", "data_010.dat")

    val LEGENDS = ModPack(
        "Legends",
        listOf(
            PackMod("Legends", "register_legends.nut"),
            PackMod("Legends Assets", "mod_legends_assets.nut"),
            MSU,
            MODERN_HOOKS,
        ),
        EXPANSIONS,
    )

    val REFORGED = ModPack(
        "Reforged",
        listOf(
            PackMod("Reforged Core", "mod_reforged.nut"),
            PackMod("Reforged Assets", "mod_reforged_assets/mod_reforged_assets_registration.nut"),
            MSU,
            MODERN_HOOKS,
            PackMod("Modular Vanilla", "mod_modular_vanilla.nut"),
            PackMod("Nested Tooltips", "mod_nested_tooltips.nut"),
            PackMod("Dynamic Perks", "dynamic_perks.nut"),
            PackMod("Dynamic Spawns", "dynamic_spawns.nut"),
            PackMod("Item Tables", "mod_item_tables.nut"),
            PackMod("Stack Based Skills", "mod_stack_based_skills.nut"),
            PackMod("Unified Perk Descriptions", "upd_aa.nut"),
        ),
        EXPANSIONS,
    )

    private val ALL = listOf(LEGENDS, REFORGED)
    private val SCRIPTS = ALL.flatMap { it.mods }.map { it.script }.distinct()

    fun of(profile: String): ModPack? = ALL.firstOrNull { it.name.equals(profile, ignoreCase = true) }

    private val known = ConcurrentHashMap<String, Set<String>>()

    /** Which of the scripts above a zip has. */
    fun scriptsIn(zip: File): Set<String> = known.getOrPut("${zip.path}|${zip.length()}|${zip.lastModified()}") {
        runCatching {
            ZipFile(zip).use { z -> SCRIPTS.filterTo(HashSet()) { z.getEntry(PRELOAD + it) != null } }
        }.getOrDefault(emptySet())
    }

    /**
     * What the profile's pack needs and what of it is there. In the player's own profile this is about each big mod
     * that is on there.
     */
    fun check(profile: String, mods: List<BBModEntry>, dlcs: List<BBDlcStatus>): List<PackCheck> {
        val preset = of(profile)
        val packs = if (preset != null) listOf(preset) else ALL.filter { pack ->
            mods.any { it.enabled && pack.mods.first().script in it.scripts }
        }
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

    /** Both change the same parts of the game. */
    fun clash(mods: List<BBModEntry>): Boolean =
        ALL.count { pack -> mods.any { it.enabled && pack.mods.first().script in it.scripts } } > 1
}
