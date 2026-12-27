package org.openbros.android

import android.annotation.SuppressLint
import android.content.Context
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.webkit.WebView
import org.openbros.recomp.CoherentWebViewBridge
import kotlin.math.hypot

/**
 * Invisible view on top of the game picture and the game's HTML UI. Both fill the screen, so for
 * every touch or click it asks the page whether an HTML element is there. The whole gesture then
 * goes to the page, or to the game world.
 */
@SuppressLint("ViewConstructor")
class GameInputRouter(
    context: Context,
    private val webView: WebView,
    private val bridge: CoherentWebViewBridge,
    private val toGame: (MotionEvent) -> Unit,
    private val onCursorMoved: (x: Float, y: Float) -> Unit,
    private val onPointerOverPage: (x: Float, y: Float) -> Unit,
) : View(context) {
    private enum class Target { NONE, ASKING, PAGE, GAME }

    private var target = Target.NONE
    private var gesture = 0
    private var askedAt = 0L
    // While the page is busy. Can hold several whole gestures: quick taps, none of which may get lost.
    private val waiting = ArrayDeque<MotionEvent>()
    private var hover: MotionEvent? = null
    private var askingHover = false

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) {
            // An answer that never came, as when the page was replaced, must not hold up every later touch.
            if (target == Target.ASKING && SystemClock.uptimeMillis() - askedAt > LOST_ANSWER_MS) {
                waiting.forEach { it.recycle() }
                waiting.clear()
                target = Target.NONE
            }
            if (target != Target.ASKING) ask(event)
        }
        route(event)
        if (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL) {
            if (target != Target.ASKING) target = Target.NONE
        }
        return true
    }

    override fun onGenericMotionEvent(event: MotionEvent): Boolean {
        if (!event.isFromSource(InputDevice.SOURCE_CLASS_POINTER)) return super.onGenericMotionEvent(event)
        when (event.actionMasked) {
            MotionEvent.ACTION_HOVER_ENTER, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_HOVER_EXIT -> {
                onCursorMoved(event.x, event.y)
                sendToPage(event)
                hoverGame(event)
            }
            MotionEvent.ACTION_SCROLL -> {
                val copy = MotionEvent.obtain(event)
                bridge.hitTestUi(event.x / width.coerceAtLeast(1), event.y / height.coerceAtLeast(1)) { onPage ->
                    if (onPage) sendToPage(copy) else toGame(copy)
                    copy.recycle()
                }
            }
            else -> route(event) // ACTION_BUTTON_PRESS and ACTION_BUTTON_RELEASE
        }
        return true
    }

    /** The world under a menu must not react to a mouse on the menu. */
    private fun hoverGame(event: MotionEvent) {
        hover?.recycle()
        hover = MotionEvent.obtain(event)
        if (askingHover) return // the answer below takes the newest position
        askingHover = true
        val asked = event.x to event.y
        bridge.hitTestUi(event.x / width.coerceAtLeast(1), event.y / height.coerceAtLeast(1)) { onPage ->
            askingHover = false
            val latest = hover
            hover = null
            if (latest != null) {
                if (hypot(latest.x - asked.first, latest.y - asked.second) > MOVED_ON) {
                    hoverGame(latest) // the answer is about a place that the mouse has left
                } else if (onPage) {
                    onPointerOverPage(latest.x, latest.y)
                } else {
                    toGame(latest)
                }
                latest.recycle()
            }
        }
    }

    private fun ask(down: MotionEvent) {
        target = Target.ASKING
        askedAt = SystemClock.uptimeMillis()
        val asked = ++gesture
        val finger = down.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER
        bridge.hitTestUi(down.x / width.coerceAtLeast(1), down.y / height.coerceAtLeast(1), finger) { onPage ->
            if (asked == gesture && target == Target.ASKING) decide(if (onPage) Target.PAGE else Target.GAME)
        }
    }

    private fun decide(to: Target) {
        target = to
        while (waiting.isNotEmpty()) {
            val next = waiting.first()
            if (target == Target.NONE && next.actionMasked == MotionEvent.ACTION_DOWN) {
                // Asked only now: the gesture before it may have opened or closed a window.
                ask(next)
                if (target == Target.ASKING) return
            }
            if (waiting.isEmpty()) return // an answer that came at once has sent the rest
            waiting.removeFirst()
            deliver(next)
            val ended = next.actionMasked == MotionEvent.ACTION_UP || next.actionMasked == MotionEvent.ACTION_CANCEL
            next.recycle()
            if (ended) target = Target.NONE
        }
    }

    private fun route(event: MotionEvent) {
        if (target == Target.ASKING) waiting.add(MotionEvent.obtain(event)) else deliver(event)
    }

    private fun deliver(event: MotionEvent) {
        when (target) {
            Target.PAGE -> {
                // The game places its tooltips at its own cursor.
                if (event.actionMasked == MotionEvent.ACTION_DOWN) onPointerOverPage(event.x, event.y)
                sendToPage(event)
            }
            Target.GAME -> toGame(event)
            else -> Unit
        }
    }

    private fun sendToPage(event: MotionEvent) {
        val copy = MotionEvent.obtain(event)
        val touch = when (event.actionMasked) {
            MotionEvent.ACTION_HOVER_ENTER, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_HOVER_EXIT,
            MotionEvent.ACTION_SCROLL, MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> false
            else -> true
        }
        if (touch) webView.dispatchTouchEvent(copy) else webView.dispatchGenericMotionEvent(copy)
        copy.recycle()
    }

    private companion object {
        const val LOST_ANSWER_MS = 3000L
        const val MOVED_ON = 24f // pixels
    }
}
