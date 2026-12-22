package org.openbros.android.launcher

import org.json.JSONArray
import org.json.JSONObject

/**
 * Controller buttons & canonical 2-button chords adapted from OpenWSE2 for Battle Brothers'
 * official console-style Tactical Combat, World Map, and UI schemes (+ MSU mod hotkeys).
 */
enum class PadButton(
    val id: String,
    val xboxLabel: String,
    val psLabel: String,
    val comboOrder: Int,
) {
    A("A", "A", "✕", 10),
    B("B", "B", "○", 11),
    X("X", "X", "□", 12),
    Y("Y", "Y", "△", 13),
    LB("LB", "LB", "L1", 4),
    RB("RB", "RB", "R1", 5),
    LT("LT", "LT", "L2", 6),
    RT("RT", "RT", "R2", 7),
    L3("L3", "L3", "L3", 8),
    R3("R3", "R3", "R3", 9),
    UP("UP", "D-pad ↑", "D-pad ↑", 0),
    DOWN("DOWN", "D-pad ↓", "D-pad ↓", 1),
    LEFT("LEFT", "D-pad ←", "D-pad ←", 2),
    RIGHT("RIGHT", "D-pad →", "D-pad →", 3);

    val label: String get() = if (xboxLabel == psLabel) xboxLabel else "$xboxLabel / $psLabel"

    companion object {
        fun fromId(id: String): PadButton? = entries.firstOrNull { it.id == id }
    }
}

data class PadChord(val first: PadButton, val second: PadButton? = null) {
    val isCombo: Boolean get() = second != null
    val id: String get() = if (second != null) "${first.id}+${second.id}" else first.id
    val label: String get() = if (second != null) "${first.label} + ${second.label}" else first.label

    companion object {
        fun of(a: PadButton, b: PadButton? = null): PadChord {
            if (b == null || a == b) return PadChord(a, null)
            return if (a.comboOrder <= b.comboOrder) PadChord(a, b) else PadChord(b, a)
        }

        fun parse(raw: String?): PadChord? {
            if (raw.isNullOrBlank() || raw == "NONE") return null
            val parts = raw.split('+').mapNotNull { PadButton.fromId(it.trim()) }.distinct()
            return when (parts.size) {
                1 -> PadChord(parts[0], null)
                2 -> of(parts[0], parts[1])
                else -> null
            }
        }
    }
}

enum class PadContext(val displayName: String) {
    TACTICAL("Tactical Combat"),
    WORLD_MAP("World Map"),
    UI("Menus & Inventory"),
}

/** Battle Brothers controller actions mapped to Win32 VK codes (or synthetic mouse clicks). */
enum class PadAction(
    val id: String,
    val context: PadContext,
    val title: String,
    val vkCode: Int,
    val defaultChord: PadChord?,
) {
    // Tactical Combat (console-style defaults)
    TAC_SELECT("tac_select", PadContext.TACTICAL, "Select / Attack (LMB)", 0x01, PadChord(PadButton.A)),
    TAC_CANCEL("tac_cancel", PadContext.TACTICAL, "Cancel / Move (RMB)", 0x02, PadChord(PadButton.B)),
    TAC_END_TURN("tac_end_turn", PadContext.TACTICAL, "End Turn (Space)", 0x20, PadChord(PadButton.Y)),
    TAC_WAIT("tac_wait", PadContext.TACTICAL, "Wait (Enter)", 0x0D, PadChord(PadButton.X)),
    TAC_NEXT_SKILL("tac_next_skill", PadContext.TACTICAL, "Next Skill", 0x09, PadChord(PadButton.RB)),
    TAC_PREV_SKILL("tac_prev_skill", PadContext.TACTICAL, "Previous Skill", 0x09, PadChord(PadButton.LB)),
    TAC_ZOOM_IN("tac_zoom_in", PadContext.TACTICAL, "Zoom In", 0xBB, PadChord(PadButton.RT)),
    TAC_ZOOM_OUT("tac_zoom_out", PadContext.TACTICAL, "Zoom Out", 0xBD, PadChord(PadButton.LT)),
    TAC_CENTER_CAM("tac_center_cam", PadContext.TACTICAL, "Center Camera (C)", 0x43, PadChord(PadButton.L3)),
    TAC_INVENTORY("tac_inventory", PadContext.TACTICAL, "Switch Weapon / Bags (I)", 0x49, PadChord(PadButton.UP)),
    TAC_ELEVATION("tac_elevation", PadContext.TACTICAL, "Toggle Elevation Overlay (T)", 0x54, PadChord(PadButton.LEFT)),
    TAC_BLOCKED("tac_blocked", PadContext.TACTICAL, "Toggle Blocked Tiles (B)", 0x42, PadChord(PadButton.RIGHT)),
    TAC_RETREAT("tac_retreat", PadContext.TACTICAL, "Retreat / Flee (F)", 0x46, PadChord.of(PadButton.LB, PadButton.DOWN)),

    // World Map
    WORLD_SELECT("world_select", PadContext.WORLD_MAP, "Move / Interact (LMB)", 0x01, PadChord(PadButton.A)),
    WORLD_PAUSE("world_pause", PadContext.WORLD_MAP, "Pause / Resume (Space)", 0x20, PadChord(PadButton.X)),
    WORLD_SPEED_1("world_speed_1", PadContext.WORLD_MAP, "Normal Speed (1)", 0x31, PadChord(PadButton.LB)),
    WORLD_SPEED_2("world_speed_2", PadContext.WORLD_MAP, "Fast Speed (2)", 0x32, PadChord(PadButton.RB)),
    WORLD_CAMP("world_camp", PadContext.WORLD_MAP, "Camp (T)", 0x54, PadChord(PadButton.Y)),
    WORLD_ROSTER("world_roster", PadContext.WORLD_MAP, "Company Roster (C)", 0x43, PadChord(PadButton.UP)),
    WORLD_INVENTORY("world_inventory", PadContext.WORLD_MAP, "Inventory (I)", 0x49, PadChord(PadButton.DOWN)),
    WORLD_QUICKSAVE("world_quicksave", PadContext.WORLD_MAP, "Quicksave (F5)", 0x74, PadChord.of(PadButton.LB, PadButton.Y)),

    // Menus & Inventory
    UI_CLICK("ui_click", PadContext.UI, "Left Click", 0x01, PadChord(PadButton.A)),
    UI_EQUIP("ui_equip", PadContext.UI, "Equip / Loot / Sell (RMB)", 0x02, PadChord(PadButton.X)),
    UI_BACK("ui_back", PadContext.UI, "Close / Back (Esc)", 0x1B, PadChord(PadButton.B)),
    UI_CONFIRM("ui_confirm", PadContext.UI, "Confirm (Enter)", 0x0D, PadChord(PadButton.Y));
}

/** Auto-detected MSU mod keybind or player-added custom hotkey. */
data class ModKeybindDef(
    val id: String,
    val label: String,
    val vkCode: Int,
    val needCtrl: Boolean = false,
    val needShift: Boolean = false,
    val needAlt: Boolean = false,
    val sourceMod: String = "",
) {
    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("label", label)
        .put("vk", vkCode)
        .put("ctrl", needCtrl)
        .put("shift", needShift)
        .put("alt", needAlt)
        .put("sourceMod", sourceMod)

    companion object {
        fun fromJson(obj: JSONObject): ModKeybindDef? {
            val id = obj.optString("id", "").trim()
            val vk = obj.optInt("vk", 0)
            if (id.isEmpty() || vk !in 1..255) return null
            return ModKeybindDef(
                id = id,
                label = obj.optString("label", id),
                vkCode = vk,
                needCtrl = obj.optBoolean("ctrl", false),
                needShift = obj.optBoolean("shift", false),
                needAlt = obj.optBoolean("alt", false),
                sourceMod = obj.optString("sourceMod", ""),
            )
        }
    }
}

data class PadModBinding(val def: ModKeybindDef, val chord: PadChord? = null)

data class GamepadBindings(
    val chords: Map<PadAction, PadChord?> = PadAction.entries.associateWith { it.defaultChord },
    val customBinds: List<PadModBinding> = emptyList(),
    val swapSticks: Boolean = false,
    val cursorSpeed: Float = 1.0f,
) {
    fun chordFor(action: PadAction): PadChord? =
        if (chords.containsKey(action)) chords[action] else action.defaultChord

    fun toJson(): JSONObject {
        val obj = JSONObject()
            .put("swapSticks", swapSticks)
            .put("cursorSpeed", cursorSpeed.toDouble())
        val mapObj = JSONObject()
        for (a in PadAction.entries) {
            mapObj.put(a.id, chordFor(a)?.id ?: "NONE")
        }
        obj.put("actions", mapObj)
        val modArr = JSONArray()
        for (b in customBinds) {
            modArr.put(JSONObject().put("def", b.def.toJson()).put("chord", b.chord?.id ?: "NONE"))
        }
        obj.put("customBinds", modArr)
        return obj
    }

    companion object {
        fun fromJson(raw: String?): GamepadBindings {
            if (raw.isNullOrBlank()) return GamepadBindings()
            return try {
                val obj = JSONObject(raw)
                val mapObj = obj.optJSONObject("actions")
                val actions = PadAction.entries.associateWith { a ->
                    if (mapObj != null && mapObj.has(a.id)) PadChord.parse(mapObj.optString(a.id)) else a.defaultChord
                }
                val mods = mutableListOf<PadModBinding>()
                val modArr = obj.optJSONArray("customBinds")
                if (modArr != null) {
                    for (i in 0 until modArr.length()) {
                        val row = modArr.optJSONObject(i) ?: continue
                        val def = row.optJSONObject("def")?.let { ModKeybindDef.fromJson(it) } ?: continue
                        mods.add(PadModBinding(def, PadChord.parse(row.optString("chord"))))
                    }
                }
                GamepadBindings(
                    chords = actions,
                    customBinds = mods,
                    swapSticks = obj.optBoolean("swapSticks", false),
                    cursorSpeed = obj.optDouble("cursorSpeed", 1.0).toFloat().coerceIn(0.4f, 2.5f),
                )
            } catch (_: Throwable) {
                GamepadBindings()
            }
        }
    }
}
