package org.openbros.android.launcher

import org.json.JSONArray
import org.json.JSONObject
import org.openbros.android.BuildConfig
import java.io.File
import java.util.concurrent.ConcurrentHashMap

/** What a zip brings and what it asks for. */
class ModFacts(
    /** The mods in it, by the ids that they register. */
    val ids: Set<String>,
    /** Their versions, where the mod says one that can be read. */
    val versions: Map<String, String>,
    val needs: List<ModRule>,
)

/**
 * What the zips say about themselves, kept in a file: to read it out of them again would hold up every start of the
 * launcher and of the game.
 */
object ModIndex {
    /** Another version of the app may read more out of the same zip. */
    private val READER = "${BuildConfig.VERSION_NAME}/${BuildConfig.VERSION_CODE}"
    private val known = ConcurrentHashMap<String, ModFacts>()

    @Synchronized
    fun of(zips: List<File>, store: File): Map<File, ModFacts> {
        val keys = zips.associateWith { "${it.path}|${it.length()}|${it.lastModified()}" }
        if (keys.values.any { it !in known }) read(store)?.forEach { (key, facts) -> known.putIfAbsent(key, facts) }
        val new = keys.filterValues { it !in known }
        for ((zip, key) in new) known[key] = look(zip)
        if (new.isNotEmpty()) write(store, keys.values)
        return keys.mapValues { known.getValue(it.value) }
    }

    private fun look(zip: File): ModFacts {
        val rules = ModRulesReader.read(zip)
        // Compiled scripts do not show their ids. Those of the big mods are known by the names of their scripts.
        return ModFacts(rules.ids.keys + ModPacks.idsByScript(rules.scripts), rules.ids, rules.needs.filter { it.id !in rules.ids })
    }

    /** Null with none yet, a damaged one or one of another version: the zips are read again. */
    internal fun read(store: File): Map<String, ModFacts>? = runCatching {
        val all = JSONObject(store.readText())
        if (all.getString("reader") != READER) null else {
            val zips = all.getJSONObject("zips")
            zips.keys().asSequence().associateWith { key ->
                val zip = zips.getJSONObject(key)
                val ids = zip.getJSONArray("ids")
                val versions = zip.getJSONObject("versions")
                val needs = zip.getJSONArray("needs")
                ModFacts(
                    (0 until ids.length()).mapTo(LinkedHashSet()) { ids.getString(it) },
                    versions.keys().asSequence().associateWith { versions.getString(it) },
                    (0 until needs.length()).map { i ->
                        val need = needs.getJSONArray(i)
                        ModRule(need.getString(0), need.getString(1).ifEmpty { null }, need.getString(2).ifEmpty { null })
                    },
                )
            }
        }
    }.getOrNull()

    private fun write(store: File, keys: Collection<String>) {
        runCatching {
            val zips = JSONObject()
            for (key in keys) {
                val facts = known.getValue(key)
                val versions = JSONObject()
                facts.versions.forEach { (id, version) -> versions.put(id, version) }
                val needs = JSONArray()
                facts.needs.forEach { needs.put(JSONArray(listOf(it.id, it.op.orEmpty(), it.version.orEmpty()))) }
                zips.put(key, JSONObject().put("ids", JSONArray(facts.ids.toList())).put("versions", versions).put("needs", needs))
            }
            store.parentFile?.mkdirs()
            val part = File(store.path + ".part")
            part.writeText(JSONObject().put("reader", READER).put("zips", zips).toString())
            if (!part.renameTo(store)) part.delete()
        }
    }
}
