package org.openbros.android

import android.annotation.SuppressLint
import android.content.Context
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.webkit.WebView
import org.openbros.recomp.CoherentWebViewBridge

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
    private val waiting = ArrayDeque<MotionEvent>()
    private var hover: MotionEvent? = null
    private var askingHover = false

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) ask(event.x, event.y, event.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER)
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
                bridge.hitTestUi(event.x / width, event.y / height) { onPage ->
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
        bridge.hitTestUi(event.x / width.coerceAtLeast(1), event.y / height.coerceAtLeast(1)) { onPage ->
            askingHover = false
            val latest = hover
            hover = null
            if (latest != null) {
                if (onPage) onPointerOverPage(latest.x, latest.y) else toGame(latest)
                latest.recycle()
            }
        }
    }

    private fun ask(x: Float, y: Float, finger: Boolean) {
        waiting.forEach { it.recycle() }
        waiting.clear()
        target = Target.ASKING
        val asked = ++gesture
        bridge.hitTestUi(x / width.coerceAtLeast(1), y / height.coerceAtLeast(1), finger) { onPage ->
            if (asked == gesture && target == Target.ASKING) decide(if (onPage) Target.PAGE else Target.GAME)
        }
    }

    private fun decide(to: Target) {
        target = to
        var ended = false
        while (waiting.isNotEmpty()) {
            val ev = waiting.removeFirst()
            deliver(ev)
            ended = ended || ev.actionMasked == MotionEvent.ACTION_UP || ev.actionMasked == MotionEvent.ACTION_CANCEL
            ev.recycle()
        }
        if (ended) target = Target.NONE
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
}
