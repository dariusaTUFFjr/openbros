package org.openbros.android

import android.content.Context
import android.hardware.input.InputManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.view.Choreographer
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import org.openbros.recomp.CoherentWebViewBridge
import org.openbros.recomp.CoherentWebViewBridge.WorldPointer
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.roundToInt

/**
 * Plays the game with a controller. In menus a frame goes from button to button (`ControllerPage`); on the
 * map the left stick moves a cursor and the right stick the camera (`pad_cursor.h`), and in a battle the
 * D-pad goes tile by tile. The sticks count per frame of the screen, so holding one still keeps moving.
 */
internal class GameController(
    context: Context,
    private val bridge: CoherentWebViewBridge,
    private val cursor: View,
    private val openQuickOptions: () -> Unit,
    /** Size of the game's picture. */
    private val screen: () -> Pair<Int, Int>,
) : Choreographer.FrameCallback, InputManager.InputDeviceListener {
    private enum class Mode { MENU, CHARACTER, BAR, WORLD, BATTLE }

    private val devices = context.getSystemService(InputManager::class.java)
    private val later = Handler(Looper.getMainLooper())
    private var mode = Mode.MENU
    private var deviceId = 0
    private var lastFrame = 0L

    private var leftX = 0f
    private var leftY = 0f
    private var rightX = 0f
    private var rightY = 0f
    private var hatX = 0
    private var hatY = 0
    private var padX = 0 // the D-pad as keys, on controllers that send it so
    private var padY = 0
    private val triggers = BooleanArray(2)

    private var heldX = 0
    private var heldY = 0
    private var nextStep = 0L
    private var nextTrigger = 0L

    /** The controller was used last, not a finger or a mouse. */
    var active = false
        private set

    init {
        devices?.registerInputDeviceListener(this, null)
        bridge.onPadMode = ::enter
        bridge.onPadFocus = { fx, fy ->
            val (w, h) = screen()
            if (active) OpenBrosNative.nativeOnPointerOverPage(fx * w, fy * h)
        }
        bridge.onPadBack = { if (bridge.editorOpen) bridge.editorBack() else tapKey(VK_ESCAPE) }
        bridge.onPadTick = { strength -> rumble(if (strength > 1) 18 else 8, if (strength > 1) 110 else 50) }
    }

    fun close() {
        leave()
        devices?.unregisterInputDeviceListener(this)
    }

    /** As if every stick and button was let go. */
    fun rest() {
        leftX = 0f; leftY = 0f; rightX = 0f; rightY = 0f
        hatX = 0; hatY = 0; padX = 0; padY = 0
        heldX = 0; heldY = 0
        triggers.fill(false)
    }

    /** A finger, a mouse, or a window of OpenBros has the game now. */
    fun leave() {
        if (!active) return
        active = false
        later.removeCallbacksAndMessages(null)
        rest()
        cursor.visibility = View.GONE
        bridge.pad("off")
        OpenBrosNative.nativePadLeave()
    }

    private fun use(device: InputDevice?) {
        if (device != null && device.id != deviceId) {
            deviceId = device.id
            active = false
        }
        if (active || !bridge.pageReady) return
        active = true
        mode = Mode.MENU // until the page has answered
        lastFrame = 0L
        bridge.pad("on", if (device?.vendorId == VENDOR_SONY) "'ps'" else "'xbox'")
        Choreographer.getInstance().removeFrameCallback(this)
        Choreographer.getInstance().postFrameCallback(this)
    }

    private fun enter(name: String) {
        if (!active) return
        mode = when (name) {
            "world" -> Mode.WORLD
            "battle" -> Mode.BATTLE
            "bar" -> Mode.BAR
            "character" -> Mode.CHARACTER
            else -> Mode.MENU
        }
        later.removeCallbacksAndMessages(null)
        bridge.pad("hold", "false")
        // What is still held moves nothing in the new place at once.
        nextStep = maxOf(nextStep, now() + FIRST_REPEAT_MS)
        if (onMap) {
            bridge.setWorldPointer(WorldPointer.ON)
        } else {
            OpenBrosNative.nativePadLeave()
            bridge.setWorldPointer(WorldPointer.OFF)
            cursor.visibility = View.GONE
        }
    }

    private val onMap get() = mode == Mode.WORLD || mode == Mode.BATTLE

    fun isFrom(event: KeyEvent): Boolean =
        KeyEvent.isGamepadButton(event.keyCode) ||
            event.keyCode in KeyEvent.KEYCODE_DPAD_UP..KeyEvent.KEYCODE_DPAD_CENTER &&
            (event.isFromSource(InputDevice.SOURCE_GAMEPAD) || event.device?.supportsSource(InputDevice.SOURCE_GAMEPAD) == true)

    fun onKey(event: KeyEvent): Boolean {
        val down = event.action == KeyEvent.ACTION_DOWN
        val dx = when (event.keyCode) { KeyEvent.KEYCODE_DPAD_LEFT -> -1; KeyEvent.KEYCODE_DPAD_RIGHT -> 1; else -> 0 }
        val dy = when (event.keyCode) { KeyEvent.KEYCODE_DPAD_UP -> -1; KeyEvent.KEYCODE_DPAD_DOWN -> 1; else -> 0 }
        if (down && event.repeatCount > 0) return true // repeats are counted here
        if (down) use(event.device)
        if (event.keyCode == KeyEvent.KEYCODE_BUTTON_SELECT) holdForQuickOptions(down) // also while the game loads
        if (!active) return true
        if (dx != 0) padX = if (down) dx else 0
        if (dy != 0) padY = if (down) dy else 0
        // At once, not with the next picture: a short press may be over by then.
        if (dx != 0 || dy != 0) directions()
        when (event.keyCode) {
            KeyEvent.KEYCODE_BUTTON_L2 -> if (!event.device.has(MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE)) { triggers[0] = down; triggers() }
            KeyEvent.KEYCODE_BUTTON_R2 -> if (!event.device.has(MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS)) { triggers[1] = down; triggers() }
            KeyEvent.KEYCODE_BUTTON_Y -> if (mode == Mode.BATTLE) holdToEndTurn(down) else if (down) press(event.keyCode)
            else -> if (down) press(event.keyCode)
        }
        return true
    }

    /** Many controllers send a trigger both as a button and as an axis: then only the axis counts. */
    private fun InputDevice?.has(vararg axes: Int) =
        axes.any { this?.getMotionRange(it, InputDevice.SOURCE_JOYSTICK) != null }

    private fun press(keyCode: Int) {
        when (keyCode) {
            KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_DPAD_CENTER -> if (onMap) clickMap(0) else bridge.pad("press")
            KeyEvent.KEYCODE_BUTTON_B -> when (mode) {
                Mode.BATTLE -> clickMap(1)
                Mode.WORLD -> Unit
                else -> bridge.pad("back")
            }
            KeyEvent.KEYCODE_BUTTON_X -> if (onMap) tapKey(VK_SPACE) else bridge.pad("use") // pause; wait a turn
            KeyEvent.KEYCODE_BUTTON_Y -> if (mode == Mode.WORLD) tapKey(VK_C) else bridge.pad("carry")
            KeyEvent.KEYCODE_BUTTON_L1 -> shoulder(-1)
            KeyEvent.KEYCODE_BUTTON_R1 -> shoulder(1)
            KeyEvent.KEYCODE_BUTTON_START -> if (onMap || mode == Mode.BAR) tapKey(VK_ESCAPE) else bridge.pad("main")
            KeyEvent.KEYCODE_BUTTON_THUMBL -> when (mode) {
                Mode.WORLD -> tapKey(VK_X)
                Mode.BATTLE -> {
                    tapKey(VK_SHIFT)
                    later.postDelayed({ if (mode == Mode.BATTLE) OpenBrosNative.nativePadCenter() }, CAMERA_MOVE_MS)
                }
                else -> Unit
            }
            KeyEvent.KEYCODE_BUTTON_THUMBR -> if (mode == Mode.BATTLE) tapKey(VK_C)
        }
    }

    private fun shoulder(dir: Int) = when (mode) {
        Mode.WORLD -> bridge.pad("speed", "$dir")
        Mode.BATTLE -> bridge.pad("skill", "$dir")
        else -> bridge.pad("tab", "$dir")
    }

    /** A turn that ends by accident can cost a man: the button must be held. */
    private fun holdToEndTurn(down: Boolean) {
        later.removeCallbacksAndMessages(HOLD_TURN)
        bridge.pad("hold", "$down")
        if (down) {
            later.postDelayed({
                bridge.pad("hold", "false")
                if (mode == Mode.BATTLE) {
                    tapKey(VK_RETURN)
                    rumble(40, 160)
                }
            }, HOLD_TURN, HOLD_MS)
        }
    }

    private var quickOptionsOpened = false

    /** Short: the buttons around the map. Held: OpenBros' own options. */
    private fun holdForQuickOptions(down: Boolean) {
        later.removeCallbacksAndMessages(HOLD_VIEW)
        if (down) {
            quickOptionsOpened = false
            later.postDelayed({
                quickOptionsOpened = true
                openQuickOptions()
            }, HOLD_VIEW, HOLD_MS)
        } else if (!quickOptionsOpened && (onMap || mode == Mode.BAR)) {
            bridge.pad("bar")
        }
    }

    /** The buttons beside the map belong to the page, the map itself to the game. */
    private fun clickMap(button: Int) {
        val (w, h) = screen()
        val fx = (cursor.translationX + cursor.width / 2f) / w
        val fy = (cursor.translationY + cursor.height / 2f) / h
        rumble(12, 80)
        bridge.hitTestUi(fx, fy) { onPage ->
            if (!active || !onMap) return@hitTestUi
            if (onPage) {
                val value = if (button == 1) 2 else 0
                bridge.pointer("move", fx, fy, 0)
                bridge.pointer("down", fx, fy, value)
                bridge.pointer("up", fx, fy, value)
            } else {
                OpenBrosNative.nativePadClick(button)
            }
        }
    }

    /** False if the event is not for the game. */
    fun onMotion(event: MotionEvent): Boolean {
        if (!event.isFromSource(InputDevice.SOURCE_JOYSTICK) || event.actionMasked != MotionEvent.ACTION_MOVE) return false
        val device = event.device
        fun has(axis: Int) = device?.getMotionRange(axis, InputDevice.SOURCE_JOYSTICK) != null
        fun axis(axis: Int) = event.getAxisValue(axis)
        // Most controllers have the right stick on Z and RZ; some old ones on RX and RY.
        val onZ = has(MotionEvent.AXIS_Z) && has(MotionEvent.AXIS_RZ)
        val lx = axis(MotionEvent.AXIS_X)
        val ly = axis(MotionEvent.AXIS_Y)
        val rx = axis(if (onZ) MotionEvent.AXIS_Z else MotionEvent.AXIS_RX)
        val ry = axis(if (onZ) MotionEvent.AXIS_RZ else MotionEvent.AXIS_RY)
        val hx = axis(MotionEvent.AXIS_HAT_X).roundToInt()
        val hy = axis(MotionEvent.AXIS_HAT_Y).roundToInt()
        val lt = maxOf(axis(MotionEvent.AXIS_LTRIGGER), axis(MotionEvent.AXIS_BRAKE))
        val rt = maxOf(axis(MotionEvent.AXIS_RTRIGGER), axis(MotionEvent.AXIS_GAS))

        // A worn stick that never rests in its middle must not take the game from the finger.
        val meant = hypot(lx, ly) > 0.35f || hypot(rx, ry) > 0.35f || hx != 0 || hy != 0 || lt > 0.5f || rt > 0.5f
        if (meant) use(device)
        if (!active) return true
        leftX = lx; leftY = ly; rightX = rx; rightY = ry
        if (hx != hatX || hy != hatY) {
            hatX = hx; hatY = hy
            directions()
        }
        if (has(MotionEvent.AXIS_LTRIGGER) || has(MotionEvent.AXIS_BRAKE)) triggers[0] = lt > if (triggers[0]) 0.3f else 0.5f
        if (has(MotionEvent.AXIS_RTRIGGER) || has(MotionEvent.AXIS_GAS)) triggers[1] = rt > if (triggers[1]) 0.3f else 0.5f
        return true
    }

    override fun doFrame(frameTimeNanos: Long) {
        if (!active) return
        Choreographer.getInstance().postFrameCallback(this)
        val seconds = if (lastFrame == 0L) 0f else ((frameTimeNanos - lastFrame) / 1e9f).coerceIn(0f, 0.1f)
        lastFrame = frameTimeNanos

        directions()
        triggers()
        if (onMap) {
            val at = OpenBrosNative.nativePadFrame(leftX, leftY, rightX, rightY, seconds, mode == Mode.BATTLE)
            val (w, h) = screen()
            cursor.translationX = (at ushr 32).toInt() / POSITION_SCALE * w - cursor.width / 2f
            cursor.translationY = at.toInt() / POSITION_SCALE * h - cursor.height / 2f
            cursor.visibility = View.VISIBLE
        } else if (abs(rightY) > 0.2f) {
            bridge.pad("scroll", "${(rightY * abs(rightY) * 1500f * seconds).roundToInt()}")
        }
    }

    /** Steps in menus and from tile to tile: one at once, then more while it is held. */
    private fun directions() {
        var dx = if (hatX != 0) hatX else padX
        var dy = if (hatY != 0) hatY else padY
        if (!onMap && dx == 0 && dy == 0) {
            val limit = if (heldX != 0 || heldY != 0) 0.4f else 0.55f
            if (abs(leftX) >= abs(leftY)) {
                if (abs(leftX) > limit) dx = if (leftX > 0) 1 else -1
            } else if (abs(leftY) > limit) {
                dy = if (leftY > 0) 1 else -1
            }
        }
        val first = dx != heldX || dy != heldY
        heldX = dx
        heldY = dy
        if (dx == 0 && dy == 0) return
        val now = now()
        if (!first && now < nextStep) return
        nextStep = now + if (first) FIRST_REPEAT_MS else REPEAT_MS
        when (mode) {
            Mode.BATTLE -> {
                OpenBrosNative.nativePadStep(dx, dy)
                if (first) rumble(6, 40)
            }
            Mode.WORLD -> if (first) bridge.pad("bar")
            else -> if (dy != 0) bridge.pad("go", "0,$dy") else bridge.pad("go", "$dx,0")
        }
    }

    private fun triggers() {
        val dir = (if (triggers[1]) 1 else 0) - (if (triggers[0]) 1 else 0)
        val now = now()
        if (dir == 0) {
            nextTrigger = 0L
            return
        }
        if (now < nextTrigger) return
        val first = nextTrigger == 0L
        nextTrigger = now + if (first) FIRST_REPEAT_MS else if (onMap) ZOOM_MS else REPEAT_MS * 2
        when (mode) {
            Mode.WORLD, Mode.BATTLE -> OpenBrosNative.nativeOnMouseWheel(
                dir * 120, cursor.translationX + cursor.width / 2f, cursor.translationY + cursor.height / 2f
            )
            Mode.CHARACTER -> tapKey(if (dir > 0) VK_RIGHT else VK_LEFT)
            else -> bridge.pad("page", "$dir")
        }
    }

    /** In the controller, if it can. False: the phone may do it. */
    fun rumble(milliseconds: Int, amplitude: Int): Boolean {
        if (!active || !bridge.touchFeedback) return false
        val device = InputDevice.getDevice(deviceId) ?: return false
        val vibrator: Vibrator = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val manager = device.vibratorManager
            manager.vibratorIds.firstOrNull()?.let(manager::getVibrator) ?: return false
        } else {
            @Suppress("DEPRECATION")
            device.vibrator
        }
        if (!vibrator.hasVibrator()) return false
        return runCatching {
            vibrator.vibrate(VibrationEffect.createOneShot(milliseconds.toLong(), amplitude.coerceIn(1, 255)))
        }.isSuccess
    }

    private fun tapKey(vk: Int) {
        OpenBrosNative.nativeOnKeyEvent(vk, true)
        OpenBrosNative.nativeOnKeyEvent(vk, false)
    }

    private fun now() = android.os.SystemClock.uptimeMillis()

    override fun onInputDeviceAdded(id: Int) = Unit
    override fun onInputDeviceChanged(id: Int) = Unit
    override fun onInputDeviceRemoved(id: Int) {
        if (id == deviceId) leave()
    }

    companion object {
        const val FIRST_REPEAT_MS = 330L
        const val REPEAT_MS = 95L
        const val ZOOM_MS = 70L
        const val HOLD_MS = 480L
        const val CAMERA_MOVE_MS = 450L
        const val POSITION_SCALE = 1_000_000f // as in `nativePadFrame`
        const val VENDOR_SONY = 0x054C
        val HOLD_TURN = Any()
        val HOLD_VIEW = Any()

        const val VK_RETURN = 0x0D
        const val VK_SHIFT = 0x10
        const val VK_ESCAPE = 0x1B
        const val VK_SPACE = 0x20
        const val VK_LEFT = 0x25
        const val VK_RIGHT = 0x27
        const val VK_C = 0x43
        const val VK_X = 0x58
    }
}
