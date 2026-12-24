package org.openbros.android

/**
 * The keys of the on-screen keyboard, as Android key codes. A tap on Ctrl, Alt or Shift holds that key until the
 * next other key was pressed or it is tapped again, so that one finger can make combinations. Held with a finger,
 * these keys work as on a real keyboard.
 */
class HeldKeys(private val modifiers: Set<Int>, private val send: (key: Int, down: Boolean) -> Unit) {
    private val fingers = LinkedHashSet<Int>()
    private val latched = LinkedHashSet<Int>()

    /** Held modifiers that were part of a combination: letting go of them does not latch them. */
    private val used = HashSet<Int>()

    /** Every key that is down for the game. */
    val down: Set<Int> get() = fingers + latched

    fun press(key: Int) {
        if (!fingers.add(key)) return
        if (key in modifiers) {
            // Down already: this tap ends it.
            if (latched.remove(key)) used += key else send(key, true)
        } else {
            used += fingers.filter { it in modifiers }
            send(key, true)
        }
    }

    fun release(key: Int) {
        if (!fingers.remove(key)) return
        if (key in modifiers) {
            if (used.remove(key)) send(key, false) else latched += key
            return
        }
        send(key, false)
        if (fingers.none { it !in modifiers }) {
            // One by one: what is still down is asked for while each one is sent.
            latched.toList().forEach {
                latched.remove(it)
                send(it, false)
            }
        }
    }

    fun releaseAll() {
        val all = down
        fingers.clear()
        latched.clear()
        used.clear()
        all.reversed().forEach { send(it, false) }
    }
}
