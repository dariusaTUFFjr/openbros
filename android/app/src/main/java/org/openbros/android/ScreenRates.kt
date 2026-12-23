package org.openbros.android

import android.app.Activity
import android.content.Context
import android.hardware.display.DisplayManager
import android.view.Display
import kotlin.math.abs
import kotlin.math.roundToInt

/** The refresh rates of the screen, and how the game asks for one of them. */
object ScreenRates {
    /** The frame rate limits worth offering: 30 and 60, and what the screen shows beyond that. */
    fun choices(context: Context): List<Int> {
        val display = display(context) ?: return listOf(30, 60)
        return (listOf(30, 60) + modes(display).map { it.refreshRate.roundToInt() }.filter { it == 90 || it >= 120 }
            .map { minOf(it, 120) }).distinct().sorted()
    }

    /**
     * Switches the screen to the rate for `fpsCap` frames per second, 0 for no limit. Names the mode itself,
     * because some phones ignore a preferred rate.
     */
    fun apply(activity: Activity, fpsCap: Int) {
        val display = display(activity) ?: return
        val modes = modes(display)
        val fastest = modes.maxByOrNull { it.refreshRate } ?: return
        // The slowest rate that shows every frame, without a rest: 60 Hz for 30 frames.
        val wanted = if (fpsCap <= 0) fastest else modes.filter {
            val perFrame = it.refreshRate / fpsCap
            perFrame > 0.98f && abs(perFrame - perFrame.roundToInt()) < 0.02f
        }.minByOrNull { it.refreshRate } ?: fastest
        val attributes = activity.window.attributes
        attributes.preferredDisplayModeId = wanted.modeId
        attributes.preferredRefreshRate = wanted.refreshRate
        activity.window.attributes = attributes
    }

    private fun display(context: Context): Display? =
        context.getSystemService(DisplayManager::class.java)?.getDisplay(Display.DEFAULT_DISPLAY)

    /** Those with the size that the screen has now, so that a switch never changes the picture's size. */
    private fun modes(display: Display): List<Display.Mode> {
        val now = display.mode
        return display.supportedModes.filter {
            it.physicalWidth == now.physicalWidth && it.physicalHeight == now.physicalHeight
        }
    }
}
