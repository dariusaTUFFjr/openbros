package org.openbros.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.openbros.android.QuickOptionsState
import java.io.File

class QuickOptionsStoreTest {
    @get:Rule
    val folder = TemporaryFolder()

    private fun stored() = File(UserStorage.userDir(folder.root), "quick_options.json")

    @Test
    fun battleButtonsAreKeptAndReachTheLauncher() {
        QuickOptionsStore.save(folder.root, QuickOptionsState(battleButtons = 1.45f))
        assertEquals(1.45f, QuickOptionsStore.load(folder.root)!!.battleButtons, 0.001f)
        assertEquals(145, QuickOptionsStore.mergeInto(folder.root, OpenBrosConfig()).battleButtonPercent)
    }

    @Test
    fun olderOptionsLeaveTheBattleButtonsAsTheyWere() {
        stored().apply { parentFile!!.mkdirs() }.writeText("""{"uiScale":0.8,"scaledUi":true}""")
        assertEquals(1f, QuickOptionsStore.load(folder.root)!!.battleButtons, 0f)
    }

    @Test
    fun aSizeOutOfRangeIsLimited() {
        stored().apply { parentFile!!.mkdirs() }.writeText("""{"battleButtons":9}""")
        assertEquals(2f, QuickOptionsStore.load(folder.root)!!.battleButtons, 0f)
    }
}
