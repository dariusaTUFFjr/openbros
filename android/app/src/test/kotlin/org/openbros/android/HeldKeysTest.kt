package org.openbros.android

import org.junit.Assert.assertEquals
import org.junit.Test

class HeldKeysTest {
    private val sent = ArrayList<String>()
    private val keys = HeldKeys(setOf(CTRL, ALT)) { key, down -> sent += (if (down) "+" else "-") + key }

    private fun tap(key: Int) {
        keys.press(key)
        keys.release(key)
    }

    @Test
    fun aPlainKeyGoesDownAndUp() {
        tap(P)
        assertEquals(listOf("+3", "-3"), sent)
        assertEquals(emptySet<Int>(), keys.down)
    }

    @Test
    fun tappedModifiersWaitForTheNextKey() {
        tap(CTRL)
        tap(ALT)
        assertEquals(setOf(CTRL, ALT), keys.down)
        tap(P)
        assertEquals(listOf("+1", "+2", "+3", "-3", "-1", "-2"), sent)
        assertEquals(emptySet<Int>(), keys.down)
    }

    @Test
    fun aModifierThatIsLetGoIsNoLongerDown() {
        val down = ArrayList<Set<Int>>()
        lateinit var held: HeldKeys
        held = HeldKeys(setOf(CTRL, ALT)) { _, isDown -> if (!isDown) down += held.down }
        for (key in listOf(CTRL, ALT, P)) {
            held.press(key)
            held.release(key)
        }
        assertEquals(listOf(setOf(CTRL, ALT), setOf(ALT), emptySet()), down)
    }

    @Test
    fun aSecondTapLetsAModifierGo() {
        tap(CTRL)
        tap(CTRL)
        assertEquals(listOf("+1", "-1"), sent)
        tap(P)
        assertEquals(listOf("+1", "-1", "+3", "-3"), sent)
    }

    @Test
    fun aHeldModifierStaysForSeveralKeys() {
        keys.press(ALT)
        tap(P)
        tap(P)
        assertEquals(setOf(ALT), keys.down)
        keys.release(ALT)
        assertEquals(listOf("+2", "+3", "-3", "+3", "-3", "-2"), sent)
        assertEquals(emptySet<Int>(), keys.down)
    }

    @Test
    fun nothingStaysDownWhenTheKeyboardCloses() {
        tap(CTRL)
        keys.press(P)
        keys.releaseAll()
        assertEquals(listOf("+1", "+3", "-1", "-3"), sent)
        keys.release(P) // the finger leaves only now
        assertEquals(4, sent.size)
        assertEquals(emptySet<Int>(), keys.down)
    }

    private companion object {
        const val CTRL = 1
        const val ALT = 2
        const val P = 3
    }
}
