package org.openbros.android

import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import kotlin.math.roundToInt

/**
 * Native PC keyboard mapping, international dead-key composition, and landscape display helpers
 * ported from OpenWSE2 for Battle Brothers Android.
 */
object NativeKeyboardMapper {
    const val MAX_RENDER_LINES = 1080
    const val LINUX_SCANCODE_ESC = 1
    const val LINUX_SCANCODE_102ND = 86

    data class KeyMapping(val dik: Int, val vk: Int)

    fun mapKey(keyCode: Int, scanCode: Int = 0): KeyMapping {
        val effectiveCode = if (keyCode == KeyEvent.KEYCODE_BACK && scanCode == LINUX_SCANCODE_ESC) {
            KeyEvent.KEYCODE_ESCAPE
        } else {
            keyCode
        }
        if (effectiveCode == KeyEvent.KEYCODE_UNKNOWN && scanCode == LINUX_SCANCODE_102ND) {
            return KeyMapping(dik = 0x56, vk = 0xE2)
        }
        return KeyMapping(dik = mapAndroidKeyToDik(effectiveCode), vk = mapAndroidKeyToVk(effectiveCode))
    }

    fun mapAndroidKeyToDik(keyCode: Int): Int = when (keyCode) {
        KeyEvent.KEYCODE_ESCAPE -> 0x01
        KeyEvent.KEYCODE_1 -> 0x02; KeyEvent.KEYCODE_2 -> 0x03; KeyEvent.KEYCODE_3 -> 0x04
        KeyEvent.KEYCODE_4 -> 0x05; KeyEvent.KEYCODE_5 -> 0x06; KeyEvent.KEYCODE_6 -> 0x07
        KeyEvent.KEYCODE_7 -> 0x08; KeyEvent.KEYCODE_8 -> 0x09; KeyEvent.KEYCODE_9 -> 0x0A
        KeyEvent.KEYCODE_0 -> 0x0B; KeyEvent.KEYCODE_MINUS -> 0x0C; KeyEvent.KEYCODE_EQUALS -> 0x0D
        KeyEvent.KEYCODE_DEL -> 0x0E; KeyEvent.KEYCODE_TAB -> 0x0F
        KeyEvent.KEYCODE_Q -> 0x10; KeyEvent.KEYCODE_W -> 0x11; KeyEvent.KEYCODE_E -> 0x12
        KeyEvent.KEYCODE_R -> 0x13; KeyEvent.KEYCODE_T -> 0x14; KeyEvent.KEYCODE_Y -> 0x15
        KeyEvent.KEYCODE_U -> 0x16; KeyEvent.KEYCODE_I -> 0x17; KeyEvent.KEYCODE_O -> 0x18
        KeyEvent.KEYCODE_P -> 0x19; KeyEvent.KEYCODE_LEFT_BRACKET -> 0x1A; KeyEvent.KEYCODE_RIGHT_BRACKET -> 0x1B
        KeyEvent.KEYCODE_ENTER -> 0x1C; KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x9C
        KeyEvent.KEYCODE_CTRL_LEFT -> 0x1D; KeyEvent.KEYCODE_CTRL_RIGHT -> 0x9D
        KeyEvent.KEYCODE_A -> 0x1E; KeyEvent.KEYCODE_S -> 0x1F
        KeyEvent.KEYCODE_D -> 0x20; KeyEvent.KEYCODE_F -> 0x21; KeyEvent.KEYCODE_G -> 0x22
        KeyEvent.KEYCODE_H -> 0x23; KeyEvent.KEYCODE_J -> 0x24; KeyEvent.KEYCODE_K -> 0x25
        KeyEvent.KEYCODE_L -> 0x26; KeyEvent.KEYCODE_SEMICOLON -> 0x27; KeyEvent.KEYCODE_APOSTROPHE -> 0x28
        KeyEvent.KEYCODE_GRAVE -> 0x29; KeyEvent.KEYCODE_SHIFT_LEFT -> 0x2A; KeyEvent.KEYCODE_BACKSLASH -> 0x2B
        KeyEvent.KEYCODE_Z -> 0x2C; KeyEvent.KEYCODE_X -> 0x2D; KeyEvent.KEYCODE_C -> 0x2E
        KeyEvent.KEYCODE_V -> 0x2F; KeyEvent.KEYCODE_B -> 0x30; KeyEvent.KEYCODE_N -> 0x31
        KeyEvent.KEYCODE_M -> 0x32; KeyEvent.KEYCODE_COMMA -> 0x33; KeyEvent.KEYCODE_PERIOD -> 0x34
        KeyEvent.KEYCODE_SLASH -> 0x35; KeyEvent.KEYCODE_SHIFT_RIGHT -> 0x36
        KeyEvent.KEYCODE_NUMPAD_MULTIPLY -> 0x37
        KeyEvent.KEYCODE_ALT_LEFT -> 0x38; KeyEvent.KEYCODE_ALT_RIGHT -> 0xB8
        KeyEvent.KEYCODE_SPACE -> 0x39; KeyEvent.KEYCODE_CAPS_LOCK -> 0x3A
        KeyEvent.KEYCODE_F1 -> 0x3B; KeyEvent.KEYCODE_F2 -> 0x3C; KeyEvent.KEYCODE_F3 -> 0x3D
        KeyEvent.KEYCODE_F4 -> 0x3E; KeyEvent.KEYCODE_F5 -> 0x3F; KeyEvent.KEYCODE_F6 -> 0x40
        KeyEvent.KEYCODE_F7 -> 0x41; KeyEvent.KEYCODE_F8 -> 0x42; KeyEvent.KEYCODE_F9 -> 0x43
        KeyEvent.KEYCODE_F10 -> 0x44; KeyEvent.KEYCODE_NUM_LOCK -> 0x45; KeyEvent.KEYCODE_SCROLL_LOCK -> 0x46
        KeyEvent.KEYCODE_NUMPAD_7 -> 0x47; KeyEvent.KEYCODE_NUMPAD_8 -> 0x48; KeyEvent.KEYCODE_NUMPAD_9 -> 0x49
        KeyEvent.KEYCODE_NUMPAD_SUBTRACT -> 0x4A
        KeyEvent.KEYCODE_NUMPAD_4 -> 0x4B; KeyEvent.KEYCODE_NUMPAD_5 -> 0x4C; KeyEvent.KEYCODE_NUMPAD_6 -> 0x4D
        KeyEvent.KEYCODE_NUMPAD_ADD -> 0x4E
        KeyEvent.KEYCODE_NUMPAD_1 -> 0x4F; KeyEvent.KEYCODE_NUMPAD_2 -> 0x50; KeyEvent.KEYCODE_NUMPAD_3 -> 0x51
        KeyEvent.KEYCODE_NUMPAD_0 -> 0x52; KeyEvent.KEYCODE_NUMPAD_DOT -> 0x53
        KeyEvent.KEYCODE_F11 -> 0x57; KeyEvent.KEYCODE_F12 -> 0x58
        KeyEvent.KEYCODE_NUMPAD_EQUALS -> 0x8D
        KeyEvent.KEYCODE_NUMPAD_COMMA -> 0xB3
        KeyEvent.KEYCODE_NUMPAD_DIVIDE -> 0xB5; KeyEvent.KEYCODE_SYSRQ -> 0xB7; KeyEvent.KEYCODE_BREAK -> 0xC5
        KeyEvent.KEYCODE_MOVE_HOME -> 0xC7; KeyEvent.KEYCODE_DPAD_UP -> 0xC8; KeyEvent.KEYCODE_PAGE_UP -> 0xC9
        KeyEvent.KEYCODE_DPAD_LEFT -> 0xCB; KeyEvent.KEYCODE_DPAD_RIGHT -> 0xCD
        KeyEvent.KEYCODE_MOVE_END -> 0xCF; KeyEvent.KEYCODE_DPAD_DOWN -> 0xD0; KeyEvent.KEYCODE_PAGE_DOWN -> 0xD1
        KeyEvent.KEYCODE_INSERT -> 0xD2; KeyEvent.KEYCODE_FORWARD_DEL -> 0xD3
        KeyEvent.KEYCODE_META_LEFT -> 0xDB; KeyEvent.KEYCODE_META_RIGHT -> 0xDC
        KeyEvent.KEYCODE_MENU -> 0xDD
        else -> 0
    }

    fun mapAndroidKeyToVk(keyCode: Int): Int = when (keyCode) {
        KeyEvent.KEYCODE_DEL -> 0x08
        KeyEvent.KEYCODE_TAB -> 0x09
        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x0D
        KeyEvent.KEYCODE_SHIFT_LEFT, KeyEvent.KEYCODE_SHIFT_RIGHT -> 0x10
        KeyEvent.KEYCODE_CTRL_LEFT, KeyEvent.KEYCODE_CTRL_RIGHT -> 0x11
        KeyEvent.KEYCODE_ALT_LEFT, KeyEvent.KEYCODE_ALT_RIGHT -> 0x12
        KeyEvent.KEYCODE_BREAK -> 0x13
        KeyEvent.KEYCODE_CAPS_LOCK -> 0x14
        KeyEvent.KEYCODE_ESCAPE -> 0x1B
        KeyEvent.KEYCODE_SPACE -> 0x20
        KeyEvent.KEYCODE_PAGE_UP -> 0x21; KeyEvent.KEYCODE_PAGE_DOWN -> 0x22
        KeyEvent.KEYCODE_MOVE_END -> 0x23; KeyEvent.KEYCODE_MOVE_HOME -> 0x24
        KeyEvent.KEYCODE_DPAD_LEFT -> 0x25; KeyEvent.KEYCODE_DPAD_UP -> 0x26
        KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27; KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
        KeyEvent.KEYCODE_SYSRQ -> 0x2C
        KeyEvent.KEYCODE_INSERT -> 0x2D
        KeyEvent.KEYCODE_FORWARD_DEL -> 0x2E
        in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> 0x30 + (keyCode - KeyEvent.KEYCODE_0)
        in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> 0x41 + (keyCode - KeyEvent.KEYCODE_A)
        KeyEvent.KEYCODE_META_LEFT -> 0x5B; KeyEvent.KEYCODE_META_RIGHT -> 0x5C
        KeyEvent.KEYCODE_MENU -> 0x5D
        in KeyEvent.KEYCODE_NUMPAD_0..KeyEvent.KEYCODE_NUMPAD_9 -> 0x60 + (keyCode - KeyEvent.KEYCODE_NUMPAD_0)
        KeyEvent.KEYCODE_NUMPAD_MULTIPLY -> 0x6A; KeyEvent.KEYCODE_NUMPAD_ADD -> 0x6B
        KeyEvent.KEYCODE_NUMPAD_COMMA -> 0x6C; KeyEvent.KEYCODE_NUMPAD_SUBTRACT -> 0x6D
        KeyEvent.KEYCODE_NUMPAD_DOT -> 0x6E; KeyEvent.KEYCODE_NUMPAD_DIVIDE -> 0x6F
        in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12 -> 0x70 + (keyCode - KeyEvent.KEYCODE_F1)
        KeyEvent.KEYCODE_NUM_LOCK -> 0x90; KeyEvent.KEYCODE_SCROLL_LOCK -> 0x91
        KeyEvent.KEYCODE_SEMICOLON -> 0xBA
        KeyEvent.KEYCODE_EQUALS, KeyEvent.KEYCODE_NUMPAD_EQUALS -> 0xBB
        KeyEvent.KEYCODE_COMMA -> 0xBC; KeyEvent.KEYCODE_MINUS -> 0xBD
        KeyEvent.KEYCODE_PERIOD -> 0xBE; KeyEvent.KEYCODE_SLASH -> 0xBF
        KeyEvent.KEYCODE_GRAVE -> 0xC0; KeyEvent.KEYCODE_LEFT_BRACKET -> 0xDB
        KeyEvent.KEYCODE_BACKSLASH -> 0xDC; KeyEvent.KEYCODE_RIGHT_BRACKET -> 0xDD
        KeyEvent.KEYCODE_APOSTROPHE -> 0xDE
        else -> 0
    }

    fun isLauncherQuickMenuShortcut(
        keyCode: Int,
        isShiftPressed: Boolean,
        isCtrlPressed: Boolean,
        isAltPressed: Boolean,
    ): Boolean {
        if (keyCode == KeyEvent.KEYCODE_ESCAPE && isShiftPressed && !isCtrlPressed && !isAltPressed) return true
        if (keyCode == KeyEvent.KEYCODE_F11 && !isShiftPressed && !isCtrlPressed && !isAltPressed) return true
        return false
    }

    fun isAlphabeticPhysicalKeyboard(device: InputDevice?): Boolean {
        if (device == null || device.isVirtual) return false
        return (device.sources and InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD &&
            device.keyboardType == InputDevice.KEYBOARD_TYPE_ALPHABETIC
    }

    fun cappedLandscapeRenderSize(
        viewW: Int,
        viewH: Int,
        maxRenderLines: Int = MAX_RENDER_LINES,
    ): Pair<Int, Int>? {
        if (viewW <= 0 || viewH <= 0) return null
        val landW = maxOf(viewW, viewH)
        val landH = minOf(viewW, viewH)
        if (landH <= maxRenderLines) return null
        val scale = maxRenderLines.toFloat() / landH.toFloat()
        val outW = ((landW * scale).roundToInt() and 1.inv()).coerceAtLeast(2)
        val outH = ((landH * scale).roundToInt() and 1.inv()).coerceAtLeast(2)
        return outW to outH
    }

    fun aspectButtonScale(widthPx: Float, heightPx: Float): Float {
        if (widthPx <= 1f || heightPx <= 1f) return 1f
        return ((widthPx / heightPx) / 1.85f).coerceIn(0.70f, 1.0f)
    }

    class DeadKeyAccumulator {
        private var pendingAccent: Int = 0

        fun reset() { pendingAccent = 0 }

        fun consume(unicodeChar: Int): IntArray {
            if (unicodeChar == 0) return IntArray(0)
            if ((unicodeChar and KeyCharacterMap.COMBINING_ACCENT) != 0) {
                val accent = unicodeChar and KeyCharacterMap.COMBINING_ACCENT_MASK
                if (pendingAccent != 0) {
                    val prev = pendingAccent
                    pendingAccent = 0
                    return if (prev == accent) intArrayOf(accent) else intArrayOf(prev, accent)
                }
                pendingAccent = accent
                return IntArray(0)
            }
            if (pendingAccent != 0) {
                val accent = pendingAccent
                pendingAccent = 0
                val combined = KeyCharacterMap.getDeadChar(accent, unicodeChar)
                return if (combined != 0) intArrayOf(combined) else intArrayOf(accent, unicodeChar)
            }
            return intArrayOf(unicodeChar)
        }
    }
}
